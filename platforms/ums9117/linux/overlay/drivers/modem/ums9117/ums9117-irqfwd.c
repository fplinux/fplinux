// SPDX-License-Identifier: GPL-2.0-only
/*
 * UMS9117 (INOI 244): hand modem interrupt lines to a process.
 *
 * mocord runs stock MOCOR's modem code in a Linux process.
 * Stock's interrupt handlers must run there too, but the interrupt controller
 * belongs to Linux. This driver claims a line for the process that has
 * /dev/mocirq open; when it fires the line is masked, the process gets a
 * signal and reads which lines are waiting, runs stock's handler (which
 * quiets the source), and unmasks the line again:
 *
 *   fd = open("/dev/mocirq", O_RDWR | O_NONBLOCK);
 *   ioctl(fd, MOCIRQ_IOC_SIGNAL, signo);     signal to send (0 = none)
 *   ioctl(fd, MOCIRQ_IOC_CLAIM, spi);        interrupt number as stock counts
 *   read(fd, &mask, 4);                      bit n = n-th line of the DT node
 *   ioctl(fd, MOCIRQ_IOC_ACK, mask);         unmask those lines
 *   ioctl(fd, MOCIRQ_IOC_INDEX, spi);        which bit a line is
 *
 * The lines come from the device tree node ("interrupts" and, in the same
 * order, "itel,lines"). One opener at a time; closing releases everything.
 * A line another driver holds gives -EBUSY; on INOI 244 the sprd-mailbox
 * and Bluetooth nodes are disabled in the board DT so lines 68/69 are free.
 */
#include <linux/fs.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <uapi/linux/sched/types.h>
#include <linux/sched.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pid.h>
#include <linux/platform_device.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define MOCIRQ_MAX 16
#define MOCIRQ_IOC_SIGNAL _IOW('q', 1, int)
#define MOCIRQ_IOC_CLAIM _IOW('q', 2, int)
#define MOCIRQ_IOC_ACK _IOW('q', 3, unsigned int)
#define MOCIRQ_IOC_INDEX _IOW('q', 4, int)

struct mocirq {
	struct device *dev;
	struct miscdevice misc;
	unsigned long open;
	unsigned int n;
	int irq[MOCIRQ_MAX];
	u32 line[MOCIRQ_MAX];
	unsigned long claimed,
		masked; /* bit per line; claimed under ctl_lock, masked under lock */
	struct mutex ctl_lock; /* serializes CLAIM/SIGNAL/release */
	spinlock_t lock;
	unsigned long pending;
	unsigned long count[MOCIRQ_MAX];
	wait_queue_head_t wait;
	struct pid *pid;
	int signo;
};

struct mocirq_line { /* request_irq cookie */
	struct mocirq *m;
	unsigned int idx;
};
static struct mocirq_line mocirq_cookie[MOCIRQ_MAX];

static irqreturn_t mocirq_handler(int irq, void *data)
{
	struct mocirq_line *l = data;
	struct mocirq *m = l->m;
	struct pid *pid;
	int signo;
	unsigned long flags;

	spin_lock_irqsave(&m->lock, flags);
	if (!(m->masked & BIT(l->idx))) {
		disable_irq_nosync(irq);
		m->masked |= BIT(l->idx);
	}
	m->pending |= BIT(l->idx);
	m->count[l->idx]++;
	pid = m->pid;
	signo = m->signo;
	spin_unlock_irqrestore(&m->lock, flags);
	wake_up_interruptible(&m->wait);
	if (pid && signo)
		kill_pid(pid, signo, 1);
	return IRQ_HANDLED;
}

/*
 * Under PREEMPT_RT the handler runs in an interrupt thread, by default at
 * SCHED_FIFO 50: the same priority as mocord's stock threads, so the GSM
 * DSP's mailbox interrupt would wait behind whichever stock thread is
 * running, and the DSP answers within 4.6 ms or asserts. Run it above them.
 * (Without forced threading there is no thread and nothing to do.)
 */
#define MOCIRQ_THREAD_PRIO 80

static void mocirq_boost(unsigned int irq, void *cookie)
{
	struct sched_param sp = { .sched_priority = MOCIRQ_THREAD_PRIO };
	struct irq_desc *desc = irq_to_desc(irq);
	struct task_struct *thread = NULL;
	struct irqaction *a;
	unsigned long flags;

	if (!desc)
		return;
	raw_spin_lock_irqsave(&desc->lock, flags);
	for (a = desc->action; a; a = a->next) {
		if (a->dev_id == cookie && a->thread) {
			thread = get_task_struct(a->thread);
			break;
		}
	}
	raw_spin_unlock_irqrestore(&desc->lock, flags);
	if (thread) {
		sched_setscheduler_nocheck(thread, SCHED_FIFO, &sp);
		put_task_struct(thread);
	}
}

static struct mocirq *mocirq_of(struct file *file)
{
	return container_of(file->private_data, struct mocirq, misc);
}

static int mocirq_index(struct mocirq *m, u32 line)
{
	unsigned int i;

	for (i = 0; i < m->n; i++)
		if (m->line[i] == line)
			return i;
	return -ENXIO;
}

static int mocirq_open(struct inode *inode, struct file *file)
{
	struct mocirq *m = mocirq_of(file);

	if (test_and_set_bit(0, &m->open))
		return -EBUSY;
	m->pid = get_pid(task_tgid(current));
	m->signo = 0;
	m->pending = 0;
	return 0;
}

static int mocirq_release(struct inode *inode, struct file *file)
{
	struct mocirq *m = mocirq_of(file);
	unsigned long flags;
	unsigned int i;

	mutex_lock(&m->ctl_lock);
	for (i = 0; i < m->n; i++)
		if (m->claimed & BIT(i))
			free_irq(m->irq[i], &mocirq_cookie[i]);
	m->claimed = 0;
	spin_lock_irqsave(&m->lock, flags);
	m->masked = 0;
	m->pending = 0;
	m->signo = 0;
	spin_unlock_irqrestore(&m->lock, flags);
	put_pid(m->pid);
	m->pid = NULL;
	mutex_unlock(&m->ctl_lock);
	clear_bit(0, &m->open);
	return 0;
}

static long mocirq_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct mocirq *m = mocirq_of(file);
	unsigned long flags, mask;
	unsigned int i;
	int v, idx, ret;

	if (get_user(v, (int __user *)arg))
		return -EFAULT;
	switch (cmd) {
	case MOCIRQ_IOC_SIGNAL:
		if (v < 0 || v > _NSIG)
			return -EINVAL;
		mutex_lock(&m->ctl_lock);
		spin_lock_irqsave(&m->lock, flags);
		m->signo = v;
		spin_unlock_irqrestore(&m->lock, flags);
		mutex_unlock(&m->ctl_lock);
		return 0;
	case MOCIRQ_IOC_INDEX:
		return mocirq_index(m, v);
	case MOCIRQ_IOC_CLAIM:
		idx = mocirq_index(m, v);
		if (idx < 0)
			return idx;
		mutex_lock(&m->ctl_lock);
		if (m->claimed & BIT(idx)) {
			mutex_unlock(&m->ctl_lock);
			return idx;
		}
		mocirq_cookie[idx].m = m;
		mocirq_cookie[idx].idx = idx;
		ret = request_irq(m->irq[idx], mocirq_handler, 0, "mocirq",
				  &mocirq_cookie[idx]);
		if (ret) {
			mutex_unlock(&m->ctl_lock);
			return ret;
		}
		mocirq_boost(m->irq[idx], &mocirq_cookie[idx]);
		m->claimed |= BIT(idx);
		mutex_unlock(&m->ctl_lock);
		return idx;
	case MOCIRQ_IOC_ACK:
		mask = (unsigned int)v;
		for (i = 0; i < m->n; i++) {
			bool unmask = false;

			spin_lock_irqsave(&m->lock, flags);
			if ((mask & BIT(i)) && (m->masked & BIT(i))) {
				m->masked &= ~BIT(i);
				unmask = true;
			}
			spin_unlock_irqrestore(&m->lock, flags);
			if (unmask)
				enable_irq(m->irq[i]);
		}
		return 0;
	}
	return -ENOTTY;
}

static ssize_t mocirq_read(struct file *file, char __user *buf, size_t len,
			   loff_t *off)
{
	struct mocirq *m = mocirq_of(file);
	unsigned long flags;
	u32 pending;
	int ret;

	if (len < sizeof(pending))
		return -EINVAL;
	for (;;) {
		spin_lock_irqsave(&m->lock, flags);
		pending = m->pending;
		m->pending = 0;
		spin_unlock_irqrestore(&m->lock, flags);
		if (pending || (file->f_flags & O_NONBLOCK))
			break;
		ret = wait_event_interruptible(m->wait, READ_ONCE(m->pending));
		if (ret)
			return ret;
	}
	if (put_user(pending, (u32 __user *)buf)) {
		if (pending) {
			spin_lock_irqsave(&m->lock, flags);
			m->pending |= pending;
			spin_unlock_irqrestore(&m->lock, flags);
		}
		return -EFAULT;
	}
	return sizeof(pending);
}

static __poll_t mocirq_poll(struct file *file, poll_table *wait)
{
	struct mocirq *m = mocirq_of(file);

	poll_wait(file, &m->wait, wait);
	return READ_ONCE(m->pending) ? EPOLLIN | EPOLLRDNORM : 0;
}

static const struct file_operations mocirq_fops = {
	.owner = THIS_MODULE,
	.open = mocirq_open,
	.release = mocirq_release,
	.unlocked_ioctl = mocirq_ioctl,
	.read = mocirq_read,
	.poll = mocirq_poll,
};

static ssize_t lines_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct mocirq *m = dev_get_drvdata(dev);
	ssize_t n = 0;
	unsigned int i;

	for (i = 0; i < m->n; i++)
		n += sysfs_emit_at(buf, n, "%u: line %u %s%s count %lu\n", i,
				   m->line[i],
				   m->claimed & BIT(i) ? "claimed" : "free",
				   m->masked & BIT(i) ? " masked" : "",
				   m->count[i]);
	return n;
}
static DEVICE_ATTR_RO(lines);

static struct attribute *mocirq_attrs[] = { &dev_attr_lines.attr, NULL };
ATTRIBUTE_GROUPS(mocirq);

static int mocirq_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mocirq *m;
	int n, i;

	m = devm_kzalloc(dev, sizeof(*m), GFP_KERNEL);
	if (!m)
		return -ENOMEM;
	m->dev = dev;
	mutex_init(&m->ctl_lock);
	spin_lock_init(&m->lock);
	init_waitqueue_head(&m->wait);
	n = of_property_count_u32_elems(dev->of_node, "itel,lines");
	if (n <= 0 || n > MOCIRQ_MAX)
		return dev_err_probe(dev, -EINVAL,
				     "itel,lines: 1..%d entries\n", MOCIRQ_MAX);
	of_property_read_u32_array(dev->of_node, "itel,lines", m->line, n);
	for (i = 0; i < n; i++) {
		m->irq[i] = platform_get_irq(pdev, i);
		if (m->irq[i] < 0)
			return m->irq[i];
	}
	m->n = n;
	platform_set_drvdata(pdev, m);
	m->misc.minor = MISC_DYNAMIC_MINOR;
	m->misc.name = "mocirq";
	m->misc.fops = &mocirq_fops;
	m->misc.parent = dev;
	return misc_register(&m->misc);
}

static void mocirq_remove(struct platform_device *pdev)
{
	struct mocirq *m = platform_get_drvdata(pdev);

	misc_deregister(&m->misc);
}

static const struct of_device_id mocirq_of_match[] = {
	{ .compatible = "itel,ums9117-irqfwd" },
	{}
};
MODULE_DEVICE_TABLE(of, mocirq_of_match);

static struct platform_driver mocirq_driver = {
	.probe = mocirq_probe,
	.remove = mocirq_remove,
	.driver = {
		.name = "ums9117-irqfwd",
		.of_match_table = mocirq_of_match,
		.dev_groups = mocirq_groups,
		.suppress_bind_attrs = true,
	},
};
module_platform_driver(mocirq_driver);

MODULE_DESCRIPTION("UMS9117: modem interrupt lines for a user process");
MODULE_LICENSE("GPL");
