/*
 * rt_rxtest.c - E8.2 test-only virtual RTnet receive device.
 *
 * This is NOT a production device. It exists solely to exercise the
 * asynchronous RTnet RX software path in QEMU:
 *
 *      injector task
 *          -> rtnetdev_alloc_rtskb()      (frame owned by dev_pool)
 *          -> rt_eth_type_trans()         (set skb->protocol)
 *          -> rtnetif_rx()                (frame enters the global RX FIFO)
 *          -> rt_mark_stack_mgr()         (wake the rtnet-stack task)
 *      rtnet-stack task (rt_stack_mgr_task)
 *          -> rt_stack_deliver()
 *          -> RTpacket handler (rt_packet_rcv)
 *
 * A dedicated Cobalt RT producer task performs the injection. Module
 * parameters are control entry points only; they never call rtnetif_rx()
 * themselves (which requires IRQs disabled on entry).
 *
 * Copyright (C) 2026, test harness for LubanCat 5 / Xenomai 3 RTnet.
 * GPLv2.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/printk.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/netdevice.h>
#include <linux/atomic.h>
#include <linux/if_ether.h>

#include <rtnet_port.h>
#include <rtnet_internal.h>
#include <stack_mgr.h>
#include <ethernet/eth.h>

MODULE_AUTHOR("E8.2 test harness");
MODULE_DESCRIPTION("RTnet RX test device (E8.2, QEMU only)");
MODULE_LICENSE("GPL");
MODULE_INFO(e82_source, "stage18-e8.2");

/* Test frame payload: recognizable marker + sequence number. */
#define RTRX_PAYLOAD_LEN 32
#define RTRX_FRAME_LEN (ETH_HLEN + RTRX_PAYLOAD_LEN)

static struct rtnet_device *rtrx_dev;

/* --- module parameters --- */

/* Device RX pool size. Load-time only: rt_alloc_etherdev() uses it. */
static unsigned int rtrx_dev_pool = 64;
module_param_named(rtrx_dev_pool, rtrx_dev_pool, uint, 0444);
MODULE_PARM_DESC(rtrx_dev_pool,
		 "Number of buffers in the test device dev_pool (load time)");

/* EtherType of injected frames (host byte order, 0x88a4 = EtherCAT). */
static unsigned short rtrx_proto = 0x88a4;
module_param_named(rtrx_proto, rtrx_proto, ushort, 0600);
MODULE_PARM_DESC(rtrx_proto, "EtherType of injected test frames");

/* Priority of the injection producer task (below rtnet-stack's 98). */
static unsigned int rtrx_prod_prio = 97;
module_param_named(rtrx_prod_prio, rtrx_prod_prio, uint, 0444);
MODULE_PARM_DESC(rtrx_prod_prio, "Priority of the rtrx-prod task");

/* --- producer task state --- */

struct rtrx_producer {
	rtdm_task_t task;
	rtdm_event_t event;
	atomic_t pending;	/* frames requested but not yet injected */
};

static struct rtrx_producer rtrx_prod;

/* --- diagnostic counters (read-only) --- */

static atomic_t rtrx_injected = ATOMIC_INIT(0);
static atomic_t rtrx_dropped_pool = ATOMIC_INIT(0);
static atomic_t rtrx_seq = ATOMIC_INIT(0);
/* E9 TX test: start_xmit invocation and success-consumption counters. */
static atomic_t rtrx_tx_sent = ATOMIC_INIT(0);
static atomic_t rtrx_tx_consumed = ATOMIC_INIT(0);
static bool rtrx_tx_fail; /* writable: simulate send failure */

static int rtrx_atomic_get(char *buffer, const struct kernel_param *kp)
{
	return scnprintf(buffer, PAGE_SIZE, "%d\n",
			 atomic_read((atomic_t *)kp->arg));
}

static const struct kernel_param_ops rtrx_atomic_ops = {
	.get = rtrx_atomic_get,
};

module_param_cb(rtrx_injected, &rtrx_atomic_ops, &rtrx_injected, 0400);
module_param_cb(rtrx_dropped_pool, &rtrx_atomic_ops, &rtrx_dropped_pool, 0400);
module_param_cb(rtrx_tx_sent, &rtrx_atomic_ops, &rtrx_tx_sent, 0400);
module_param_cb(rtrx_tx_consumed, &rtrx_atomic_ops, &rtrx_tx_consumed, 0400);
module_param_named(rtrx_tx_fail, rtrx_tx_fail, bool, 0600);

/* --- control entry: rtrx_count (write N to request N injected frames) --- */

static int rtrx_count_set(const char *val, const struct kernel_param *kp)
{
	int n, ret;

	ret = kstrtoint(val, 0, &n);
	if (ret)
		return ret;
	if (n <= 0)
		return -EINVAL;

	atomic_add(n, &rtrx_prod.pending);
	rtdm_event_signal(&rtrx_prod.event);

	return 0;
}

static const struct kernel_param_ops rtrx_count_ops = {
	.set = rtrx_count_set,
};
module_param_cb(rtrx_count, &rtrx_count_ops, NULL, 0600);

/* --- injection --- */

static void rtrx_build_frame(struct rtskb *skb)
{
	struct ethhdr *eth;
	unsigned char *payload;
	unsigned int seq = atomic_inc_return(&rtrx_seq) - 1;

	eth = (struct ethhdr *)skb->data;
	memset(eth->h_dest, 0xff, ETH_ALEN);
	eth->h_source[0] = 0x02;
	eth->h_source[1] = 0x00;
	eth->h_source[2] = 0x00;
	eth->h_source[3] = 0x00;
	eth->h_source[4] = 0x00;
	eth->h_source[5] = 0x01;
	eth->h_proto = htons(rtrx_proto);

	payload = skb->data + ETH_HLEN;
	memset(payload, 0, RTRX_PAYLOAD_LEN);
	snprintf(payload, RTRX_PAYLOAD_LEN, "E82-RX-SMOKE-%08u", seq);

	rtskb_put(skb, RTRX_FRAME_LEN);
}

/*
 * Inject one frame through rtnetif_rx(). Called only from the producer
 * task. rtnetif_rx() -> rtskb_fifo_insert_inirq() -> rtdm_lock_get()
 * requires the OOB head domain to be stalled on entry (it asserts
 * spltest() in rtdm_lock_get). The correct Cobalt primitive is
 * splhigh()/splexit() (oob_irq_save/restore), NOT local_irq_save/restore
 * which only masks the Linux (in-band) interrupt stage.
 */
static void rtrx_inject_one(void)
{
	struct rtskb *skb;
	spl_t flags;

	skb = rtnetdev_alloc_rtskb(rtrx_dev, RTRX_FRAME_LEN);
	if (!skb) {
		/* dev_pool exhausted: distinct failure mode, counted here. */
		atomic_inc(&rtrx_dropped_pool);
		pr_warn("rtrx: dev_pool allocation failed (frame dropped)\n");
		return;
	}

	rtrx_build_frame(skb);
	skb->protocol = rt_eth_type_trans(skb, rtrx_dev);
	atomic_inc(&rtrx_injected);

	/* E10: timestamp the frame for RX producer->callback latency. */
	skb->time_stamp = rtdm_clock_read_monotonic();
	pr_info("rtrx: ctx RX-producer comm=%s cpu=%d rt=%d irq=%d\n",
		current->comm, raw_smp_processor_id(),
		rtdm_in_rt_context(), xnsched_interrupt_p());

	splhigh(flags);
	rtnetif_rx(skb);
	splexit(flags);
}

static void rtrx_producer_task(void *arg)
{
	struct rtrx_producer *p = arg;
	int count, i;

	while (!rtdm_task_should_stop()) {
		if (rtdm_event_wait(&p->event) < 0)
			break;

		count = atomic_xchg(&p->pending, 0);
		for (i = 0; i < count; i++)
			rtrx_inject_one();

		/* Wake the stack manager once per batch (level-triggered). */
		if (count > 0 && rtrx_dev->stack_event)
			rt_mark_stack_mgr(rtrx_dev);
	}
}

/* --- device operations --- */

static int rtrx_open(struct rtnet_device *rtdev)
{
	rt_stack_connect(rtdev, &STACK_manager);
	rtnetif_start_queue(rtdev);
	return 0;
}

static int rtrx_close(struct rtnet_device *rtdev)
{
	rtnetif_stop_queue(rtdev);
	rt_stack_disconnect(rtdev);
	return 0;
}

/*
 * E9 TX test: consume (drop) transmitted frames, recording the skb ownership.
 * The skb has already been transferred to dev_pool by rtdev_xmit()'s
 * rtskb_acquire() step, so skb->pool must be &rtdev->dev_pool here.
 */
static int rtrx_hard_start_xmit(struct rtskb *skb, struct rtnet_device *rtdev)
{
	nanosecs_abs_t now = rtdm_clock_read_monotonic();

	atomic_inc(&rtrx_tx_sent);
	/* E10: TX sendmsg->hard_start_xmit latency and OOB context. */
	pr_info("rtrx: ctx TX-xmit comm=%s cpu=%d rt=%d irq=%d skb_pool=%s tx_lat_ns=%lld\n",
		current->comm, raw_smp_processor_id(),
		rtdm_in_rt_context(), xnsched_interrupt_p(),
		skb->pool == &rtdev->dev_pool ? "dev_pool" : "other",
		(long long)(now - skb->time_stamp));

	if (READ_ONCE(rtrx_tx_fail)) {
		/* simulate failure: rtdev_xmit() frees the skb to dev_pool */
		pr_info("rtrx: tx_fail (rtdev_xmit will free skb)\n");
		return -EIO;
	}

	/* success: consume the skb by returning it to dev_pool */
	atomic_inc(&rtrx_tx_consumed);
	kfree_rtskb(skb);
	return 0;
}

static int __init rtrx_init(void)
{
	int err;

	pr_info("initializing RTnet RX test device (dev_pool=%u, proto=0x%04x)\n",
		rtrx_dev_pool, rtrx_proto);

	rtrx_dev = rt_alloc_etherdev(0, rtrx_dev_pool);
	if (!rtrx_dev)
		return -ENODEV;

	strcpy(rtrx_dev->name, "rtrx");
	rtrx_dev->vers = RTDEV_VERS_2_0;
	/* Give the device a stable, non-zero MAC distinct from rtlo. */
	rtrx_dev->dev_addr[0] = 0x02;
	rtrx_dev->dev_addr[1] = 0x00;
	rtrx_dev->dev_addr[2] = 0x00;
	rtrx_dev->dev_addr[3] = 0x00;
	rtrx_dev->dev_addr[4] = 0x00;
	rtrx_dev->dev_addr[5] = 0x02;

	rtrx_dev->open = rtrx_open;
	rtrx_dev->stop = rtrx_close;
	rtrx_dev->hard_start_xmit = rtrx_hard_start_xmit;

	if ((err = rt_register_rtnetdev(rtrx_dev)) != 0) {
		rtdev_free(rtrx_dev);
		rtrx_dev = NULL;
		return err;
	}

	atomic_set(&rtrx_prod.pending, 0);
	rtdm_event_init(&rtrx_prod.event, 0);

	err = rtdm_task_init(&rtrx_prod.task, "rtrx-prod", rtrx_producer_task,
			     &rtrx_prod, rtrx_prod_prio, 0);
	if (err) {
		rtdm_event_destroy(&rtrx_prod.event);
		rt_unregister_rtnetdev(rtrx_dev);
		rtdev_free(rtrx_dev);
		rtrx_dev = NULL;
		return err;
	}

	return 0;
}

static void __exit rtrx_exit(void)
{
	pr_info("removing RTnet RX test device\n");

	if (rtrx_dev) {
		rt_unregister_rtnetdev(rtrx_dev);
		rtdev_free(rtrx_dev);
		rtrx_dev = NULL;
	}

	/* Wake the producer (EIDRM) and wait for it to exit. */
	rtdm_event_destroy(&rtrx_prod.event);
	rtdm_task_destroy(&rtrx_prod.task);
}

module_init(rtrx_init);
module_exit(rtrx_exit);
