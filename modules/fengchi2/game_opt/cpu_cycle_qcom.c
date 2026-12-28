// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2022 Oplus. All rights reserved.
 */

#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/spinlock.h>
#include <linux/topology.h>

#include "game_ctrl.h"
#include "cpu_cycle_qcom.h"

struct gclk_counter {
	u64 total_cycle_counter;
	u64 prev_cycle_counter;
	spinlock_t lock;
};

struct ncc_data {
	void __iomem *base;
};

/*
 * Same as walt: topology_cluster_id is the reg index.
 * DTS reg order (NOT freq-domain name number):
 *   reg[0] / freq-domain1 -> topology cluster 0
 *   reg[1] / freq-domain2 -> topology cluster 1
 *   reg[2] / freq-domain0 -> topology cluster 2
 */
static struct gclk_counter gclk_counters[MAX_SCHED_CLUSTER_NUM];
static struct ncc_data ncc_data[MAX_SCHED_CLUSTER_NUM];
static int freq_domain_id[MAX_SCHED_CLUSTER_NUM]; /* from reg-names */
static int ncc_cluster_num;
static bool cpu_cycle_ready;

/* logical cluster list in cpufreq policy order (0,1,2...) */
static int cluster_num;
static int cluster_cpu[MAX_SCHED_CLUSTER_NUM];
static int cluster_topo_id[MAX_SCHED_CLUSTER_NUM];
static u64 last_show_cycle[MAX_SCHED_CLUSTER_NUM];
static u64 last_show_ns;
static bool cluster_cycle_first_show = true;
static DEFINE_MUTEX(cluster_cycle_mutex);

u64 game_opt_get_gclk_cycle_counter(int cpu)
{
	struct gclk_counter *ncc_counter;
	struct ncc_data *data;
	u64 cycle_counter_ret;
	unsigned long flags;
	int index;
	u64 val;

	if (!cpu_cycle_ready || cpu < 0 || cpu >= nr_cpu_ids)
		return 0;

	/* walt: resource index == topology_cluster_id */
	index = topology_cluster_id(cpu);
	if (index < 0 || index >= ncc_cluster_num || !ncc_data[index].base)
		return 0;

	data = &ncc_data[index];
	ncc_counter = &gclk_counters[index];
	spin_lock_irqsave(&ncc_counter->lock, flags);

	val = readq_relaxed(data->base);

	if (val < ncc_counter->prev_cycle_counter) {
		ncc_counter->total_cycle_counter += U64_MAX -
			ncc_counter->prev_cycle_counter + val;
		ncc_counter->prev_cycle_counter = val;
	} else {
		ncc_counter->total_cycle_counter += val -
			ncc_counter->prev_cycle_counter;
		ncc_counter->prev_cycle_counter = val;
	}
	cycle_counter_ret = ncc_counter->total_cycle_counter;
	spin_unlock_irqrestore(&ncc_counter->lock, flags);

	return cycle_counter_ret;
}

static void build_cluster_cpu_map(void)
{
	int i, j, topo;
	struct cpumask temp_mask;

	cluster_num = 0;
	for (i = 0; i < MAX_SCHED_CLUSTER_NUM; i++) {
		cluster_cpu[i] = -1;
		cluster_topo_id[i] = -1;
	}

	cpumask_copy(&temp_mask, cpu_present_mask);
	for_each_cpu(i, &temp_mask) {
		CLASS(policy, policy)(i);
		if (!policy)
			continue;

		for_each_cpu(j, policy->related_cpus)
			cpumask_clear_cpu(j, &temp_mask);

		topo = topology_cluster_id(policy->cpu);
		if (topo < 0 || topo >= MAX_SCHED_CLUSTER_NUM ||
		    !ncc_data[topo].base)
			continue;

		cluster_cpu[cluster_num] = policy->cpu;
		cluster_topo_id[cluster_num] = topo;
		pr_info("game_opt cpu_cycle: logical cluster %d cpu %d topo %d domain %d\n",
			cluster_num, policy->cpu, topo, freq_domain_id[topo]);
		cluster_num++;
		if (cluster_num >= MAX_SCHED_CLUSTER_NUM)
			break;
	}
}

static int cluster_cycle_show(struct seq_file *m, void *v)
{
	int i, cpu, topo, domain;
	u64 now_ns, delta_ns, delta_us;
	u64 cycle, delta_cycle, cycle_per_us;

	mutex_lock(&cluster_cycle_mutex);

	if (!cpu_cycle_ready) {
		seq_puts(m, "cpu_cycle not ready\n");
		mutex_unlock(&cluster_cycle_mutex);
		return 0;
	}

	now_ns = ktime_get_ns();
	if (cluster_cycle_first_show || now_ns <= last_show_ns)
		delta_ns = 0;
	else
		delta_ns = now_ns - last_show_ns;
	delta_us = div64_u64(delta_ns, 1000);

	seq_printf(m, "delta_time_us:%llu\n", delta_us);

	for (i = 0; i < cluster_num; i++) {
		cpu = cluster_cpu[i];
		topo = cluster_topo_id[i];
		if (cpu < 0 || topo < 0)
			continue;

		domain = freq_domain_id[topo];
		cycle = game_opt_get_gclk_cycle_counter(cpu);

		if (cluster_cycle_first_show || cycle < last_show_cycle[i])
			delta_cycle = 0;
		else
			delta_cycle = cycle - last_show_cycle[i];

		if (delta_us > 0)
			cycle_per_us = div64_u64(delta_cycle, delta_us);
		else
			cycle_per_us = 0;

		/*
		 * cluster: logical id (policy order 0/1/2...)
		 * domain: freq-domainN from DTS reg-names
		 * topo: topology_cluster_id (reg index, same as walt)
		 */
		seq_printf(m,
			   "cluster:%d domain:%d topo:%d cpu:%d cycle:%llu delta_cycle:%llu cycle_per_us:%llu\n",
			   i, domain, topo, cpu, cycle, delta_cycle, cycle_per_us);

		last_show_cycle[i] = cycle;
	}

	last_show_ns = now_ns;
	cluster_cycle_first_show = false;

	mutex_unlock(&cluster_cycle_mutex);
	return 0;
}

static int cluster_cycle_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, cluster_cycle_show, NULL);
}

static const struct proc_ops cluster_cycle_proc_ops = {
	.proc_open	= cluster_cycle_proc_open,
	.proc_read	= seq_read,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static void cpu_cycle_unmap(void)
{
	int i;

	for (i = 0; i < MAX_SCHED_CLUSTER_NUM; i++) {
		if (ncc_data[i].base) {
			iounmap(ncc_data[i].base);
			ncc_data[i].base = NULL;
		}
		cluster_cpu[i] = -1;
		cluster_topo_id[i] = -1;
		freq_domain_id[i] = -1;
	}
	cluster_num = 0;
	ncc_cluster_num = 0;
	cpu_cycle_ready = false;
}

static int parse_freq_domain_id(const char *name)
{
	unsigned int id;

	if (!name || sscanf(name, "freq-domain%u", &id) != 1)
		return -1;
	return id;
}

int cpu_cycle_init(void)
{
	struct device_node *np;
	struct resource res;
	void __iomem *base;
	const char *reg_name;
	int index, ret, mapped = 0, domain;

	pr_info("game_opt cpu_cycle: init\n");

	np = of_find_node_by_name(NULL, "qcom,cycle-cntr");
	if (!np) {
		pr_err("game_opt cpu_cycle: qcom,cycle-cntr node not found\n");
		return -ENODEV;
	}

	/*
	 * Match walt_gclk_cycle_counter_driver_probe():
	 * platform_get_resource(pdev, IORESOURCE_MEM, topology_cluster_id)
	 */
	for (index = 0; index < MAX_SCHED_CLUSTER_NUM; index++) {
		ret = of_address_to_resource(np, index, &res);
		if (ret)
			break;

		base = ioremap(res.start, resource_size(&res));
		if (!base) {
			pr_err("game_opt cpu_cycle: failed to map resource %d %pR\n",
			       index, &res);
			of_node_put(np);
			cpu_cycle_unmap();
			return -ENOMEM;
		}

		ncc_data[index].base = base;
		spin_lock_init(&gclk_counters[index].lock);

		reg_name = NULL;
		of_property_read_string_index(np, "reg-names", index, &reg_name);
		domain = parse_freq_domain_id(reg_name);
		freq_domain_id[index] = domain;
		mapped++;
		pr_info("game_opt cpu_cycle: mapped topo/reg %d (%s) %pR\n",
			index, reg_name ? reg_name : "?", &res);
	}

	of_node_put(np);

	if (!mapped) {
		pr_err("game_opt cpu_cycle: no gclk reg resource\n");
		return -ENODEV;
	}

	ncc_cluster_num = mapped;
	build_cluster_cpu_map();
	cpu_cycle_ready = true;

	if (game_opt_dir)
		proc_create_data("cluster_cycle", 0444, game_opt_dir,
				 &cluster_cycle_proc_ops, NULL);

	pr_info("game_opt cpu_cycle: init success, mapped %d clusters\n", mapped);
	return 0;
}

void cpu_cycle_exit(void)
{
	if (game_opt_dir)
		remove_proc_entry("cluster_cycle", game_opt_dir);
	cpu_cycle_unmap();
}
