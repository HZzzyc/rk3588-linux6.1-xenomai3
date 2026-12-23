/***
 *
 *  packet/af_packet.c
 *
 *  RTnet - real-time networking subsystem
 *  Copyright (C) 2003-2006 Jan Kiszka <jan.kiszka@web.de>
 *  Copyright (C) 2006 Jorge Almeida <j-almeida@criticalsoftware.com>
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
 *
 */

#include <linux/module.h>
#include <linux/sched.h>
#include <linux/err.h>
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
#include <linux/ktime.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#endif

#include <rtnet_iovec.h>
#include <rtnet_socket.h>
#include <stack_mgr.h>

MODULE_LICENSE("GPL");
MODULE_INFO(e81_source, "stage18-e8.1");
MODULE_INFO(e82_source, "stage18-e8.2");

#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
static bool e81_enable;
static unsigned int e81_release;
static atomic_t e81_hits = ATOMIC_INIT(0);
static atomic64_t e81_next_skb_id = ATOMIC64_INIT(0);
static atomic_t e81_track_errors = ATOMIC_INIT(0);
static DEFINE_RTDM_LOCK(e81_track_lock);

/* Comm of the task that last entered the callback barrier (E8.2). */
static char e81_last_comm[TASK_COMM_LEN];

#define E81_TRACK_SLOTS 1024
static struct {
	struct rtskb *skb;
	u64 id;
} e81_track[E81_TRACK_SLOTS];

static u64 e81_track_ensure(struct rtskb *skb, const char *event)
{
	rtdm_lockctx_t context;
	u64 id = 0;
	int i, free_slot = -1;

	rtdm_lock_get_irqsave(&e81_track_lock, context);
	for (i = 0; i < E81_TRACK_SLOTS; i++) {
		if (e81_track[i].skb == skb) {
			id = e81_track[i].id;
			if (!strcmp(event, "alloc_from_pool"))
				atomic_inc(&e81_track_errors);
			break;
		}
		if (!e81_track[i].skb && free_slot < 0)
			free_slot = i;
	}
	if (!id && free_slot >= 0) {
		id = atomic64_inc_return(&e81_next_skb_id);
		e81_track[free_slot].skb = skb;
		e81_track[free_slot].id = id;
	}
	rtdm_lock_put_irqrestore(&e81_track_lock, context);
	if (!id)
		atomic_inc(&e81_track_errors);
	pr_info("E81 skb id=%llu ptr=%p event=%s cpu=%d\n",
		(unsigned long long)id, skb, event, raw_smp_processor_id());
	return id;
}

static void e81_track_event(struct rtskb *skb, const char *event, bool terminal)
{
	rtdm_lockctx_t context;
	u64 id = 0;
	int i;

	rtdm_lock_get_irqsave(&e81_track_lock, context);
	for (i = 0; i < E81_TRACK_SLOTS; i++) {
		if (e81_track[i].skb == skb) {
			id = e81_track[i].id;
			if (terminal)
				e81_track[i].skb = NULL;
			break;
		}
	}
	rtdm_lock_put_irqrestore(&e81_track_lock, context);
	if (!id)
		atomic_inc(&e81_track_errors);
	pr_info("E81 skb id=%llu ptr=%p event=%s cpu=%d\n",
		(unsigned long long)id, skb, event, raw_smp_processor_id());
}

static int e81_track_errors_get(char *buffer, const struct kernel_param *param)
{
	return scnprintf(buffer, PAGE_SIZE, "%d\n",
		atomic_read(&e81_track_errors));
}

static const struct kernel_param_ops e81_track_errors_ops = {
	.get = e81_track_errors_get,
};
module_param_cb(e81_track_errors, &e81_track_errors_ops, NULL, 0400);

module_param_named(e81_enable, e81_enable, bool, 0600);
module_param_named(e81_release, e81_release, uint, 0600);

static int e81_hits_get(char *buffer, const struct kernel_param *param)
{
	return scnprintf(buffer, PAGE_SIZE, "%d\n", atomic_read(&e81_hits));
}

static const struct kernel_param_ops e81_hits_ops = {
	.get = e81_hits_get,
};
module_param_cb(e81_hits, &e81_hits_ops, NULL, 0400);

/*
 * E8.1.1: the e81_flush hook was removed. rtdm_device_flush_fds() is not
 * exported by the Cobalt core, so rtpacket.ko failed modpost with it
 * (logs/e811-02-modules-build-uncompiled-1010-source.log). Flush coverage
 * stays NOT-RUN in this stage instead of changing the RTDM core exports.
 */

/*
 * Barrier bookkeeping. inflight counts callbacks currently parked in the
 * barrier, exits counts callbacks that left it (any reason), timeouts and
 * interrupts count non-RELEASED exits, skipped counts callbacks that could
 * not park because they were not running in a Cobalt primary task.
 */
static atomic_t e81_inflight = ATOMIC_INIT(0);
static atomic_t e81_exits = ATOMIC_INIT(0);
static atomic_t e81_timeouts = ATOMIC_INIT(0);
static atomic_t e81_skipped = ATOMIC_INIT(0);
static atomic_t e81_closing_drops = ATOMIC_INIT(0);
static atomic_t e81_final_close = ATOMIC_INIT(0);
static atomic_t e81_devref_balance = ATOMIC_INIT(0);

static int e81_atomic_get(char *buffer, const struct kernel_param *param)
{
	return scnprintf(buffer, PAGE_SIZE, "%d\n",
			 atomic_read((atomic_t *)param->arg));
}

static const struct kernel_param_ops e81_atomic_ops = {
	.get = e81_atomic_get,
};
module_param_cb(e81_inflight, &e81_atomic_ops, &e81_inflight, 0400);
module_param_cb(e81_exits, &e81_atomic_ops, &e81_exits, 0400);
module_param_cb(e81_timeouts, &e81_atomic_ops, &e81_timeouts, 0400);
module_param_cb(e81_skipped, &e81_atomic_ops, &e81_skipped, 0400);
module_param_cb(e81_closing_drops, &e81_atomic_ops, &e81_closing_drops, 0400);
module_param_cb(e81_final_close, &e81_atomic_ops, &e81_final_close, 0400);
module_param_cb(e81_devref_balance, &e81_atomic_ops, &e81_devref_balance, 0400);

static int e81_last_comm_get(char *buffer, const struct kernel_param *param)
{
	return scnprintf(buffer, PAGE_SIZE, "%s\n", e81_last_comm);
}

static const struct kernel_param_ops e81_last_comm_ops = {
	.get = e81_last_comm_get,
};
module_param_cb(e81_last_comm, &e81_last_comm_ops, NULL, 0400);

/*
 * E8.2-D device-reference tracking. A skb that is enqueued to a socket
 * incoming queue holds an independent reference on skb->rtdev (the device
 * is a bare pointer otherwise, and could be freed by a concurrent driver
 * unload). e81_devref_get/put wrap rtdev_reference/dereference and keep a
 * running balance so the test harness can verify every acquire is paired
 * with exactly one release (balance must return to 0).
 */
static inline int e81_devref_get(struct rtskb *skb)
{
	int ret = rtdev_reference(skb->rtdev);

	if (ret) {
		atomic_inc(&e81_devref_balance);
		e81_track_event(skb, "devref_acquire", false);
	}
	return ret;
}

static inline void e81_devref_put(struct rtskb *skb)
{
	e81_track_event(skb, "devref_release", false);
	atomic_dec(&e81_devref_balance);
	rtdev_dereference(skb->rtdev);
}

/*
 * Kernel-side safety net only; the controller must release long before.
 * Must stay below CONFIG_XENO_OPT_WATCHDOG_TIMEOUT (4 s here) even though
 * the wait below sleeps and therefore does not keep the CPU in primary
 * mode. Any TIMEOUT exit is a test FAIL, never a pass.
 */
#define E81_BARRIER_DEADLINE_NS 2000000000ULL
#define E81_BARRIER_POLL_NS 1000000ULL

/* Free buffers in an rtskb pool; diagnostic only, O(pool size). */
static unsigned int e81_pool_free(struct rtskb_pool *pool)
{
	rtdm_lockctx_t context;
	struct rtskb *skb;
	unsigned int count = 0;

	rtdm_lock_get_irqsave(&pool->queue.lock, context);
	for (skb = pool->queue.first; skb; skb = skb->next)
		count++;
	rtdm_lock_put_irqrestore(&pool->queue.lock, context);
	return count;
}

static int e81_callback_barrier(struct rtsocket *sock, struct rtskb *skb)
{
	nanosecs_abs_t deadline;
	unsigned int release;
	int hit, ret = 0;
	const char *reason;

	if (!READ_ONCE(e81_enable))
		return 0;

	/*
	 * dispatch has already locked this FD and dropped rt_packets_lock;
	 * no spinlock is held and IRQs are enabled here. Sleeping is only
	 * legal from a Cobalt thread running in primary mode (RTloopback:
	 * the sender's own thread; real NIC: the rtnet-stack task).
	 */
	hit = atomic_inc_return(&e81_hits);
	strncpy(e81_last_comm, current->comm, TASK_COMM_LEN - 1);
	e81_last_comm[TASK_COMM_LEN - 1] = '\0';
	if (!rtdm_in_rt_context() || xnsched_interrupt_p() ||
	    rtdm_task_current() == NULL) {
		atomic_inc(&e81_skipped);
		atomic_inc(&e81_exits);
		pr_err("E81 barrier_exit=%d reason=SKIPPED_CONTEXT cpu=%d comm=%s\n",
		       hit, raw_smp_processor_id(), e81_last_comm);
		return hit;
	}

	release = READ_ONCE(e81_release);
	deadline = rtdm_clock_read_monotonic() + E81_BARRIER_DEADLINE_NS;
	atomic_inc(&e81_inflight);
	pr_info("E81 barrier_hit=%d fd=%d cpu=%d comm=%s release=%u owner=%s devpool_free=%u sockpool_free=%u\n",
		hit, rtdm_fd_ufd(rt_socket_fd(sock)), raw_smp_processor_id(),
		e81_last_comm, release,
		skb->pool == &skb->rtdev->dev_pool ? "dev_pool" :
		skb->pool == &sock->skb_pool ? "sock_pool" : "other",
		e81_pool_free(&skb->rtdev->dev_pool),
		e81_pool_free(&sock->skb_pool));
	/* Bounded sleeping poll: the CPU returns to Linux between polls. */
	while (READ_ONCE(e81_enable) &&
	       READ_ONCE(e81_release) == release &&
	       rtdm_clock_read_monotonic() < deadline) {
		ret = rtdm_task_sleep(E81_BARRIER_POLL_NS);
		if (ret)
			break;
	}
	if (!READ_ONCE(e81_enable))
		reason = "DISABLED";
	else if (READ_ONCE(e81_release) != release)
		reason = "RELEASED";
	else if (ret)
		reason = "INTERRUPTED";
	else
		reason = "TIMEOUT";
	if (reason[0] == 'T' || reason[0] == 'I')
		atomic_inc(&e81_timeouts);
	atomic_dec(&e81_inflight);
	atomic_inc(&e81_exits);
	if (reason[0] == 'T' || reason[0] == 'I')
		pr_err("E81 barrier_exit=%d reason=%s ret=%d cpu=%d seq=%u\n",
		       hit, reason, ret, raw_smp_processor_id(),
		       READ_ONCE(e81_release));
	else
		pr_info("E81 barrier_exit=%d reason=%s cpu=%d seq=%u\n", hit,
			reason, raw_smp_processor_id(), READ_ONCE(e81_release));
	return hit;
}
#else
static inline int e81_callback_barrier(struct rtsocket *sock,
				       struct rtskb *skb) { return 0; }
static inline u64 e81_track_ensure(struct rtskb *skb, const char *event)
{
	return 0;
}
static inline void e81_track_event(struct rtskb *skb, const char *event,
				   bool terminal) { }
static inline int e81_devref_get(struct rtskb *skb)
{
	return rtdev_reference(skb->rtdev);
}
static inline void e81_devref_put(struct rtskb *skb)
{
	rtdev_dereference(skb->rtdev);
}
#endif

/***
 *  rt_packet_rcv
 */
static int rt_packet_rcv(struct rtskb *skb, struct rtpacket_type *pt)
{
	struct rtsocket *sock =
		container_of(pt, struct rtsocket, prot.packet.packet_type);
	int ifindex = sock->prot.packet.ifindex;
	void (*callback_func)(struct rtdm_fd *, void *);
	void *callback_arg;
	rtdm_lockctx_t context;
	int e81_hit;
	u64 e81_skb_id;

	e81_skb_id = e81_track_ensure(skb, "callback_enter");

	trace_cobalt_rtnet_socket(rt_socket_fd(sock),
				  rtdm_fd_ufd(rt_socket_fd(sock)), 7, 0);
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
	/* E10: RX producer->callback latency and OOB context. */
	pr_info("E10 ctx RX-callback comm=%s cpu=%d rt=%d irq=%d rx_lat_ns=%lld\n",
		current->comm, raw_smp_processor_id(),
		rtdm_in_rt_context(), xnsched_interrupt_p(),
		(long long)(rtdm_clock_read_monotonic() - skb->time_stamp));
#endif
	e81_hit = e81_callback_barrier(sock, skb);

	if (unlikely((ifindex != 0) && (ifindex != skb->rtdev->ifindex))) {
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
		e81_track_event(skb, "dispatch_handoff", true);
#endif
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
		pr_info("E81 callback_exit hit=%d id=%llu fd=%d reason=IFINDEX\n",
			e81_hit, (unsigned long long)e81_skb_id,
			rtdm_fd_ufd(rt_socket_fd(sock)));
#endif
		return -EUNATCH;
	}

#ifdef CONFIG_XENO_DRIVERS_NET_ETH_P_ALL
	if (pt->type == htons(ETH_P_ALL)) {
		struct rtskb *clone_skb = rtskb_clone(skb, &sock->skb_pool);
		if (clone_skb == NULL)
			goto out;
		e81_track_event(skb, "dispatch_handoff", true);
		skb = clone_skb;
		e81_skb_id = e81_track_ensure(skb, "clone");
		/*
		 * E8.2-D/E.6.2: the clone is enqueued with a bare skb->rtdev;
		 * hold an independent device reference. This can now fail when
		 * the device was detached during the callback. On failure, free
		 * the clone and let the original skb continue.
		 */
		if (!e81_devref_get(skb)) {
			e81_track_event(skb, "devref_get_failed", true);
			kfree_rtskb(skb);
			goto out;
		}
	} else
#endif /* CONFIG_XENO_DRIVERS_NET_ETH_P_ALL */
	{
		/*
		 * E8.2-D/E.6.2: hold the device reference BEFORE rtskb_acquire()
		 * releases the dev_pool checkout reference, closing the
		 * refcount-zero window that would otherwise let a concurrent
		 * driver unload free the device while this skb is enqueued.
		 * This can now fail when the device was detached during the
		 * callback. On failure, do NOT enqueue and do NOT release an
		 * un-acquired reference: return non-zero so rt_stack_deliver()
		 * frees the skb back to dev_pool (the skb still holds its
		 * dev_pool checkout reference).
		 */
		if (!e81_devref_get(skb)) {
			e81_track_event(skb, "devref_get_failed", true);
			return -ENODEV;
		}
		if (unlikely(rtskb_acquire(skb, &sock->skb_pool) < 0)) {
			e81_track_event(skb, "drop_pool_exhausted", false);
			/* release the socket-side ref; skb stays in dev_pool */
			e81_devref_put(skb);
			e81_track_event(skb, "free_to_pool", true);
			kfree_rtskb(skb);
			goto out;
		}
	}
	e81_track_event(skb, "pool_acquire", false);

	rtdm_lock_get_irqsave(&sock->param_lock, context);
	if (test_bit(RT_SOCKET_CLOSING, &sock->flags)) {
		rtdm_lock_put_irqrestore(&sock->param_lock, context);
		trace_cobalt_rtnet_socket(rt_socket_fd(sock),
					  rtdm_fd_ufd(rt_socket_fd(sock)), 8, 0);
		e81_track_event(skb, "drop_closing", false);
		e81_devref_put(skb);
		e81_track_event(skb, "free_to_pool", true);
		kfree_rtskb(skb);
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
		atomic_inc(&e81_closing_drops);
#endif
		goto out;
	}
	rtskb_queue_tail(&sock->incoming, skb);
	e81_track_event(skb, "enqueue", false);
	trace_cobalt_rtnet_socket(rt_socket_fd(sock),
				  rtdm_fd_ufd(rt_socket_fd(sock)), 9, 0);
	callback_func = sock->callback_func;
	callback_arg = sock->callback_arg;
	rtdm_lock_put_irqrestore(&sock->param_lock, context);
	rtdm_sem_up(&sock->pending_sem);

	if (callback_func)
		callback_func(rt_socket_fd(sock), callback_arg);

out:
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
	pr_info("E81 callback_exit hit=%d id=%llu fd=%d cpu=%d\n",
		e81_hit, (unsigned long long)e81_skb_id,
		rtdm_fd_ufd(rt_socket_fd(sock)),
		raw_smp_processor_id());
#endif
	return 0;
}

static bool rt_packet_trylock(struct rtpacket_type *pt)
{
	struct rtsocket *sock =
		container_of(pt, struct rtsocket, prot.packet.packet_type);
	struct rtdm_fd *fd = rtdm_private_to_fd(sock);

	if (rtdm_fd_lock(fd) < 0)
		return false;
	trace_cobalt_rtnet_socket(fd, rtdm_fd_ufd(fd), 6, 0);
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
	pr_info("E81 fd_ref_held fd=%d\n", rtdm_fd_ufd(fd));
#endif

	return true;
}

static void rt_packet_unlock(struct rtpacket_type *pt)
{
	struct rtsocket *sock =
		container_of(pt, struct rtsocket, prot.packet.packet_type);
	struct rtdm_fd *fd = rtdm_private_to_fd(sock);

	trace_cobalt_rtnet_socket(fd, rtdm_fd_ufd(fd), 10, 0);
	rtdm_fd_unlock(fd);
}

/***
 *  rt_packet_bind
 */
static int rt_packet_bind(struct rtdm_fd *fd, struct rtsocket *sock,
			  const struct sockaddr *addr, socklen_t addrlen)
{
	struct sockaddr_ll _sll, *sll;
	struct rtpacket_type *pt = &sock->prot.packet.packet_type;
	int new_type;
	int ret;
	rtdm_lockctx_t context;

	if (addrlen < sizeof(struct sockaddr_ll))
		return -EINVAL;

	sll = rtnet_get_arg(fd, &_sll, addr, sizeof(_sll));
	if (IS_ERR(sll))
		return PTR_ERR(sll);

	if (sll->sll_family != AF_PACKET)
		return -EINVAL;

	new_type =
		(sll->sll_protocol != 0) ? sll->sll_protocol : sock->protocol;

	rtdm_lock_get_irqsave(&sock->param_lock, context);
	if (test_bit(RT_SOCKET_CLOSING, &sock->flags)) {
		rtdm_lock_put_irqrestore(&sock->param_lock, context);
		return -EBADF;
	}

	/* release existing binding */
	if (pt->type != 0)
		rtdev_remove_pack(pt);

	pt->type = new_type;
	sock->prot.packet.ifindex = sll->sll_ifindex;

	/* if protocol is non-zero, register the packet type */
	if (new_type != 0) {
		pt->handler = rt_packet_rcv;
		pt->err_handler = NULL;
		pt->trylock = rt_packet_trylock;
		pt->unlock = rt_packet_unlock;

		ret = rtdev_add_pack(pt);
	} else
		ret = 0;

	rtdm_lock_put_irqrestore(&sock->param_lock, context);

	return ret;
}

/***
 *  rt_packet_getsockname
 */
static int rt_packet_getsockname(struct rtdm_fd *fd, struct rtsocket *sock,
				 struct sockaddr *addr, socklen_t *addrlen)
{
	struct sockaddr_ll _sll, *sll;
	struct rtnet_device *rtdev;
	rtdm_lockctx_t context;
	socklen_t _namelen, *namelen;
	int ret;

	namelen = rtnet_get_arg(fd, &_namelen, addrlen, sizeof(_namelen));
	if (IS_ERR(namelen))
		return PTR_ERR(namelen);

	if (*namelen < sizeof(struct sockaddr_ll))
		return -EINVAL;

	sll = rtnet_get_arg(fd, &_sll, addr, sizeof(_sll));
	if (IS_ERR(sll))
		return PTR_ERR(sll);

	rtdm_lock_get_irqsave(&sock->param_lock, context);

	sll->sll_family = AF_PACKET;
	sll->sll_ifindex = sock->prot.packet.ifindex;
	sll->sll_protocol = sock->protocol;

	rtdm_lock_put_irqrestore(&sock->param_lock, context);

	rtdev = rtdev_get_by_index(sll->sll_ifindex);
	if (rtdev != NULL) {
		sll->sll_hatype = rtdev->type;
		sll->sll_halen = rtdev->addr_len;
		memcpy(sll->sll_addr, rtdev->dev_addr, rtdev->addr_len);
		rtdev_dereference(rtdev);
	} else {
		sll->sll_hatype = 0;
		sll->sll_halen = 0;
	}

	*namelen = sizeof(struct sockaddr_ll);

	ret = rtnet_put_arg(fd, addr, sll, sizeof(*sll));
	if (ret)
		return ret;

	return rtnet_put_arg(fd, addrlen, namelen, sizeof(*namelen));
}

/***
 * rt_packet_socket - initialize a packet socket
 */
static int rt_packet_socket(struct rtdm_fd *fd, int protocol)
{
	struct rtsocket *sock = rtdm_fd_to_private(fd);
	int ret;

	if ((ret = rt_socket_init(fd, protocol)) != 0)
		return ret;

	sock->prot.packet.packet_type.type = protocol;
	sock->prot.packet.ifindex = 0;
	sock->prot.packet.packet_type.trylock = rt_packet_trylock;
	sock->prot.packet.packet_type.unlock = rt_packet_unlock;

	/* if protocol is non-zero, register the packet type */
	if (protocol != 0) {
		sock->prot.packet.packet_type.handler = rt_packet_rcv;
		sock->prot.packet.packet_type.err_handler = NULL;

		if ((ret = rtdev_add_pack(&sock->prot.packet.packet_type)) <
		    0) {
			rt_socket_cleanup(fd);
			return ret;
		}
	}

	return 0;
}

/***
 *  rt_packet_close
 */
static void rt_packet_close(struct rtdm_fd *fd)
{
	struct rtsocket *sock = rtdm_fd_to_private(fd);
	struct rtpacket_type *pt = &sock->prot.packet.packet_type;
	struct rtskb *del;
	rtdm_lockctx_t context;
	int purged = 0;

	trace_cobalt_rtnet_socket(fd, rtdm_fd_ufd(fd), 3, 0);
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
	atomic_inc(&e81_final_close);
#endif
	rtdm_lock_get_irqsave(&sock->param_lock, context);

	if (pt->type != 0) {
		rtdev_remove_pack(pt);
		pt->type = 0;
	}

	rtdm_lock_put_irqrestore(&sock->param_lock, context);

	/* free packets in incoming queue */
	while ((del = rtskb_dequeue(&sock->incoming)) != NULL) {
		e81_track_event(del, "purge", false);
		e81_devref_put(del);
		e81_track_event(del, "free_to_pool", true);
		kfree_rtskb(del);
		purged++;
	}
	trace_cobalt_rtnet_socket(fd, rtdm_fd_ufd(fd), 4, purged);

	rt_socket_cleanup(fd);
}

static void rt_packet_close_notify(struct rtdm_fd *fd)
{
	struct rtsocket *sock = rtdm_fd_to_private(fd);
	struct rtpacket_type *pt = &sock->prot.packet.packet_type;
	rtdm_lockctx_t context;
	int waiters, i;

	rtdm_lock_get_irqsave(&sock->param_lock, context);
	if (test_and_set_bit(RT_SOCKET_CLOSING, &sock->flags)) {
		rtdm_lock_put_irqrestore(&sock->param_lock, context);
		return;
	}
	if (pt->type != 0) {
		rtdev_remove_pack(pt);
		pt->type = 0;
	}
	waiters = atomic_read(&sock->recv_waiters);
	rtdm_lock_put_irqrestore(&sock->param_lock, context);

	trace_cobalt_rtnet_socket(fd, rtdm_fd_ufd(fd), 5, waiters);
	for (i = 0; i < waiters; i++)
		rtdm_sem_up(&sock->pending_sem);
}

/***
 *  rt_packet_ioctl
 */
static int rt_packet_ioctl(struct rtdm_fd *fd, unsigned int request,
			   void __user *arg)
{
	struct rtsocket *sock = rtdm_fd_to_private(fd);
	const struct _rtdm_setsockaddr_args *setaddr;
	struct _rtdm_setsockaddr_args _setaddr;
	const struct _rtdm_getsockaddr_args *getaddr;
	struct _rtdm_getsockaddr_args _getaddr;

	/* fast path for common socket IOCTLs */
	if (_IOC_TYPE(request) == RTIOC_TYPE_NETWORK)
		return rt_socket_common_ioctl(fd, request, arg);

	switch (request) {
	case _RTIOC_BIND:
		setaddr = rtnet_get_arg(fd, &_setaddr, arg, sizeof(_setaddr));
		if (IS_ERR(setaddr))
			return PTR_ERR(setaddr);
		return rt_packet_bind(fd, sock, setaddr->addr,
				      setaddr->addrlen);

	case _RTIOC_GETSOCKNAME:
		getaddr = rtnet_get_arg(fd, &_getaddr, arg, sizeof(_getaddr));
		if (IS_ERR(getaddr))
			return PTR_ERR(getaddr);
		return rt_packet_getsockname(fd, sock, getaddr->addr,
					     getaddr->addrlen);

	default:
		return rt_socket_if_ioctl(fd, request, arg);
	}
}

/***
 *  rt_packet_recvmsg
 */
static ssize_t rt_packet_recvmsg(struct rtdm_fd *fd, struct user_msghdr *msg,
				 int msg_flags)
{
	struct rtsocket *sock = rtdm_fd_to_private(fd);
	ssize_t len;
	size_t copy_len;
	struct rtskb *rtskb;
	struct sockaddr_ll sll;
	int ret;
	nanosecs_rel_t timeout = sock->timeout;
	socklen_t namelen;
	struct iovec iov_fast[RTDM_IOV_FASTMAX], *iov;
	rtdm_lockctx_t context;

	if (msg->msg_iovlen < 0)
		return -EINVAL;

	if (msg->msg_iovlen == 0)
		return 0;

	ret = rtdm_get_iovec(fd, &iov, msg, iov_fast);
	if (ret)
		return ret;
	/* non-blocking receive? */
	if (msg_flags & MSG_DONTWAIT)
		timeout = -1;

	atomic_inc(&sock->recv_waiters);
	rtdm_lock_get_irqsave(&sock->param_lock, context);
	if (test_bit(RT_SOCKET_CLOSING, &sock->flags)) {
		rtdm_lock_put_irqrestore(&sock->param_lock, context);
		atomic_dec(&sock->recv_waiters);
		rtdm_drop_iovec(iov, iov_fast);
		return -EBADF;
	}
	rtdm_lock_put_irqrestore(&sock->param_lock, context);

	trace_cobalt_rtnet_socket(fd, rtdm_fd_ufd(fd), 1, timeout);
	ret = rtdm_sem_timeddown(&sock->pending_sem, timeout, NULL);
	atomic_dec(&sock->recv_waiters);
	trace_cobalt_rtnet_socket(fd, rtdm_fd_ufd(fd), 2, ret);
	rtdm_lock_get_irqsave(&sock->param_lock, context);
	if (test_bit(RT_SOCKET_CLOSING, &sock->flags)) {
		rtdm_lock_put_irqrestore(&sock->param_lock, context);
		rtdm_drop_iovec(iov, iov_fast);
		return -EBADF;
	}
	rtdm_lock_put_irqrestore(&sock->param_lock, context);
	if (unlikely(ret < 0))
		switch (ret) {
		default:
			ret = -EBADF; /* socket has been closed */
			fallthrough;
		case -EWOULDBLOCK:
		case -ETIMEDOUT:
		case -EINTR:
			rtdm_drop_iovec(iov, iov_fast);
			return ret;
		}

	rtskb = rtskb_dequeue_chain(&sock->incoming);
	RTNET_ASSERT(rtskb != NULL, return -EFAULT;);
	e81_track_event(rtskb, "dequeue", false);

	/* copy the address if required. */
	if (msg->msg_name) {
		struct rtnet_device *rtdev = rtskb->rtdev;
		memset(&sll, 0, sizeof(sll));
		sll.sll_family = AF_PACKET;
		sll.sll_hatype = rtdev->type;
		sll.sll_protocol = rtskb->protocol;
		sll.sll_pkttype = rtskb->pkt_type;
		sll.sll_ifindex = rtdev->ifindex;

		if (msg->msg_namelen < 0) {
			ret = -EINVAL;
			goto fail;
		}
		namelen = min(sizeof(sll), (size_t)msg->msg_namelen);

		/* Ethernet specific - we rather need some parse handler here */
		memcpy(sll.sll_addr, rtskb->mac.ethernet->h_source, ETH_ALEN);
		sll.sll_halen = ETH_ALEN;
		ret = rtnet_put_arg(fd, msg->msg_name, &sll, namelen);
		if (ret)
			goto fail;

		msg->msg_namelen = sizeof(sll);
	}

	/* Include the header in raw delivery */
	if (rtdm_fd_to_context(fd)->device->driver->socket_type != SOCK_DGRAM)
		rtskb_push(rtskb, rtskb->data - rtskb->mac.raw);

	/* The data must not be longer than the available buffer size */
	copy_len = rtskb->len;
	len = rtdm_get_iov_flatlen(iov, msg->msg_iovlen);
	if (len < 0) {
		copy_len = len;
		goto out;
	}

	if (copy_len > len) {
		copy_len = len;
		msg->msg_flags |= MSG_TRUNC;
	}

	copy_len = rtnet_write_to_iov(fd, iov, msg->msg_iovlen, rtskb->data,
				      copy_len);
out:
	if ((msg_flags & MSG_PEEK) == 0) {
		e81_devref_put(rtskb);
		e81_track_event(rtskb, "free_to_pool", true);
		kfree_rtskb(rtskb);
	} else {
		e81_track_event(rtskb, "peek_borrow", false);
		rtdm_lock_get_irqsave(&sock->param_lock, context);
		if (test_bit(RT_SOCKET_CLOSING, &sock->flags)) {
			rtdm_lock_put_irqrestore(&sock->param_lock, context);
			e81_track_event(rtskb, "drop_closing_peek", false);
			e81_devref_put(rtskb);
			e81_track_event(rtskb, "free_to_pool", true);
			kfree_rtskb(rtskb);
		} else {
			rtskb_queue_head(&sock->incoming, rtskb);
			e81_track_event(rtskb, "peek_requeue", false);
			rtdm_lock_put_irqrestore(&sock->param_lock, context);
			rtdm_sem_up(&sock->pending_sem);
		}
	}

	rtdm_drop_iovec(iov, iov_fast);

	return copy_len;
fail:
	copy_len = ret;
	goto out;
}

/***
 *  rt_packet_sendmsg
 */
static ssize_t rt_packet_sendmsg(struct rtdm_fd *fd,
				 const struct user_msghdr *msg, int msg_flags)
{
	struct rtsocket *sock = rtdm_fd_to_private(fd);
	size_t len;
	struct sockaddr_ll _sll, *sll;
	struct rtnet_device *rtdev;
	struct rtskb *rtskb;
	unsigned short proto;
	unsigned char *addr;
	int ifindex;
	ssize_t ret;
	struct iovec iov_fast[RTDM_IOV_FASTMAX], *iov;

	if (msg_flags & MSG_OOB) /* Mirror BSD error message compatibility */
		return -EOPNOTSUPP;
	if (msg_flags & ~MSG_DONTWAIT)
		return -EINVAL;

	if (msg->msg_iovlen < 0)
		return -EINVAL;

	if (msg->msg_iovlen == 0)
		return 0;

	ret = rtdm_get_iovec(fd, &iov, msg, iov_fast);
	if (ret)
		return ret;

	if (msg->msg_name == NULL) {
		/* Note: We do not care about races with rt_packet_bind here -
	   the user has to do so. */
		ifindex = sock->prot.packet.ifindex;
		proto = sock->prot.packet.packet_type.type;
		addr = NULL;
		sll = NULL;
	} else {
		sll = rtnet_get_arg(fd, &_sll, msg->msg_name, sizeof(_sll));
		if (IS_ERR(sll)) {
			ret = PTR_ERR(sll);
			goto abort;
		}

		if ((msg->msg_namelen < sizeof(struct sockaddr_ll)) ||
		    (msg->msg_namelen <
		     (sll->sll_halen +
		      offsetof(struct sockaddr_ll, sll_addr))) ||
		    ((sll->sll_family != AF_PACKET) &&
		     (sll->sll_family != AF_UNSPEC))) {
			ret = -EINVAL;
			goto abort;
		}

		ifindex = sll->sll_ifindex;
		proto = sll->sll_protocol;
		addr = sll->sll_addr;
	}

	if ((rtdev = rtdev_get_by_index(ifindex)) == NULL) {
		ret = -ENODEV;
		goto abort;
	}

	len = rtdm_get_iov_flatlen(iov, msg->msg_iovlen);
	rtskb = alloc_rtskb(rtdev->hard_header_len + len, &sock->skb_pool);
	if (rtskb == NULL) {
		ret = -ENOBUFS;
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
		pr_info("E81 send_enobufs source=socket_pool sockpool_free=%u cpu=%d\n",
			e81_pool_free(&sock->skb_pool),
			raw_smp_processor_id());
#endif
		goto out;
	}
	e81_track_ensure(rtskb, "alloc_from_pool");

	/* If an RTmac discipline is active, this becomes a pure sanity check to
       avoid writing beyond rtskb boundaries. The hard check is then performed
       upon rtdev_xmit() by the discipline's xmit handler. */
	if (len >
	    rtdev->mtu +
		    ((rtdm_fd_to_context(fd)->device->driver->socket_type ==
		      SOCK_RAW) ?
			     rtdev->hard_header_len :
			     0)) {
		ret = -EMSGSIZE;
		goto err;
	}

	if ((sll != NULL) && (sll->sll_halen != rtdev->addr_len)) {
		ret = -EINVAL;
		goto err;
	}

	rtskb_reserve(rtskb, rtdev->hard_header_len);

	rtskb->rtdev = rtdev;
	rtskb->priority = sock->priority;

	if (rtdev->hard_header) {
		int hdr_len;

		ret = -EINVAL;
		hdr_len = rtdev->hard_header(rtskb, rtdev, ntohs(proto), addr,
					     NULL, len);
		if (rtdm_fd_to_context(fd)->device->driver->socket_type !=
		    SOCK_DGRAM) {
			rtskb->tail = rtskb->data;
			rtskb->len = 0;
		} else if (hdr_len < 0)
			goto err;
	}

	ret = rtnet_read_from_iov(fd, iov, msg->msg_iovlen,
				  rtskb_put(rtskb, len), len);

	/* E10: timestamp for TX sendmsg->hard_start_xmit latency. */
	rtskb->time_stamp = rtdm_clock_read_monotonic();

	if ((rtdev->flags & IFF_UP) != 0) {
		if ((ret = rtdev_xmit(rtskb)) == 0)
			ret = len;
#ifdef CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST
		else {
			/*
			 * rtdev_xmit() freed rtskb on every error path. For
			 * RTloopback -ENOBUFS can only come from the
			 * rtskb_acquire(&rtdev->dev_pool) compensation step:
			 * no carrier gives -EAGAIN and rt_loopback_xmit()
			 * always returns 0. Pointer is compared, not used.
			 */
			e81_track_event(rtskb, "xmit_error_freed_by_rtdev",
					true);
			pr_info("E81 xmit_error ret=%zd dev=%s devpool_free=%u sockpool_free=%u cpu=%d\n",
				ret, rtdev->name,
				e81_pool_free(&rtdev->dev_pool),
				e81_pool_free(&sock->skb_pool),
				raw_smp_processor_id());
		}
#endif
	} else {
		ret = -ENETDOWN;
		goto err;
	}

out:
	rtdev_dereference(rtdev);
abort:
	rtdm_drop_iovec(iov, iov_fast);

	return ret;
err:
	e81_track_event(rtskb, "drop_send_error", false);
	e81_track_event(rtskb, "free_to_pool", true);
	kfree_rtskb(rtskb);
	goto out;
}

static struct rtdm_driver packet_proto_drv = {
    .profile_info =     RTDM_PROFILE_INFO(packet,
					RTDM_CLASS_NETWORK,
					RTDM_SUBCLASS_RTNET,
					RTNET_RTDM_VER),
    .device_flags =     RTDM_PROTOCOL_DEVICE,
    .device_count =     1,
    .context_size =     sizeof(struct rtsocket),

    .protocol_family =  PF_PACKET,
    .socket_type =      SOCK_DGRAM,


    .ops = {
	.socket =       rt_packet_socket,
	.close =        rt_packet_close,
	.close_notify = rt_packet_close_notify,
	.ioctl_rt =     rt_packet_ioctl,
	.ioctl_nrt =    rt_packet_ioctl,
	.recvmsg_rt =   rt_packet_recvmsg,
	.sendmsg_rt =   rt_packet_sendmsg,
	.select =       rt_socket_select_bind,
    },
};

static struct rtdm_device packet_proto_dev = {
	.driver = &packet_proto_drv,
	.label = "packet",
};

static struct rtdm_driver raw_packet_proto_drv = {
    .profile_info =     RTDM_PROFILE_INFO(raw_packet,
					RTDM_CLASS_NETWORK,
					RTDM_SUBCLASS_RTNET,
					RTNET_RTDM_VER),
    .device_flags =     RTDM_PROTOCOL_DEVICE,
    .device_count =     1,
    .context_size =     sizeof(struct rtsocket),

    .protocol_family =  PF_PACKET,
    .socket_type =      SOCK_RAW,

    .ops = {
	.socket =       rt_packet_socket,
	.close =        rt_packet_close,
	.close_notify = rt_packet_close_notify,
	.ioctl_rt =     rt_packet_ioctl,
	.ioctl_nrt =    rt_packet_ioctl,
	.recvmsg_rt =   rt_packet_recvmsg,
	.sendmsg_rt =   rt_packet_sendmsg,
	.select =       rt_socket_select_bind,
    },
};

static struct rtdm_device raw_packet_proto_dev = {
	.driver = &raw_packet_proto_drv,
	.label = "raw_packet",
};

static int __init rt_packet_proto_init(void)
{
	int err;

	err = rtdm_dev_register(&packet_proto_dev);
	if (err)
		return err;

	err = rtdm_dev_register(&raw_packet_proto_dev);
	if (err)
		rtdm_dev_unregister(&packet_proto_dev);

	return err;
}

static void rt_packet_proto_release(void)
{
	rtdm_dev_unregister(&packet_proto_dev);
	rtdm_dev_unregister(&raw_packet_proto_dev);
}

module_init(rt_packet_proto_init);
module_exit(rt_packet_proto_release);

/**********************************************************
 * Utilities                                              *
 **********************************************************/

static int hex2int(unsigned char hex_char)
{
	if ((hex_char >= '0') && (hex_char <= '9'))
		return hex_char - '0';
	else if ((hex_char >= 'a') && (hex_char <= 'f'))
		return hex_char - 'a' + 10;
	else if ((hex_char >= 'A') && (hex_char <= 'F'))
		return hex_char - 'A' + 10;
	else
		return -EINVAL;
}

int rt_eth_aton(unsigned char *addr_buf, const char *mac)
{
	int i = 0;
	int nibble;

	while (1) {
		if (*mac == 0)
			return -EINVAL;

		if ((nibble = hex2int(*mac++)) < 0)
			return nibble;
		*addr_buf = nibble << 4;

		if (*mac == 0)
			return -EINVAL;

		if ((nibble = hex2int(*mac++)) < 0)
			return nibble;
		*addr_buf++ |= nibble;

		if (++i == 6)
			break;

		if ((*mac == 0) || (*mac++ != ':'))
			return -EINVAL;
	}
	return 0;
}

EXPORT_SYMBOL_GPL(rt_eth_aton);
