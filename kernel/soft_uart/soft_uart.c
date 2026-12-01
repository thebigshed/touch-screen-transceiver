// SPDX-License-Identifier: GPL-2.0
/*
 * soft_uart: a bit-banged serial port on two GPIOs, /dev/ttySOFT0.
 *
 * For the Touch Screen Transceiver: the Pi Zero 2 W has only one serial port on its header,
 * and the DV3000 AMBE board uses it, so the Nextion touch screen gets this one. 8N1 only, up
 * to `max_baud` (19200 by default; 9600 is the reliable rate, and the app uses it).
 *
 *   TX  a kernel thread on the last CPU core sends each character with that core's interrupts
 *       off for its start and data bits (under 1 ms at 9600 baud), timing every bit from the
 *       character's start on the system clock, so nothing can delay a bit. (An hrtimer per bit
 *       was too easily held up: a TFT upload of 394 KB arrived with bytes corrupted.) The stop
 *       bit is sent with interrupts on; a delay there only lengthens it, which is harmless.
 *   RX  an interrupt on both edges of the RX line records each edge's time, and
 *       soft_uart_rx.h turns the times into characters; a second hrtimer ends a character
 *       after its stop bit when no further edge comes.
 *
 * Module parameters: tx_gpio (default 5, pin 29), rx_gpio (default 6, pin 31), gpio_chip
 * ("pinctrl-bcm2835", the Pi's own GPIOs), max_baud. RX has the pull-up on, so the line idles
 * high with the display unplugged.
 */
#include <linux/gpio/consumer.h>
#include <linux/gpio/machine.h>
#include <linux/hrtimer.h>
#include <linux/interrupt.h>
#include <linux/kfifo.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/spinlock.h>
#include <linux/tty.h>
#include <linux/tty_driver.h>
#include <linux/tty_flip.h>
#include <linux/wait.h>

#include "soft_uart_rx.h"

static char *gpio_chip = "pinctrl-bcm2835";
static unsigned int tx_gpio = 5;
static unsigned int rx_gpio = 6;
static unsigned int max_baud = 19200;
module_param(gpio_chip, charp, 0444);
MODULE_PARM_DESC(gpio_chip, "GPIO controller label (default pinctrl-bcm2835)");
module_param(tx_gpio, uint, 0444);
MODULE_PARM_DESC(tx_gpio, "TX GPIO number (default 5, header pin 29)");
module_param(rx_gpio, uint, 0444);
MODULE_PARM_DESC(rx_gpio, "RX GPIO number (default 6, header pin 31)");
module_param(max_baud, uint, 0444);
MODULE_PARM_DESC(max_baud, "Highest baud rate allowed (default 19200)");

static unsigned long rx_framing_errors;
module_param(rx_framing_errors, ulong, 0444);
static unsigned int tx_guard_ns = 25000;
module_param(tx_guard_ns, uint, 0644);
MODULE_PARM_DESC(tx_guard_ns, "Interrupts are held off for this long before each sent edge, so the edge "
		 "is on time (default 25000; 0: never)");
static bool tx_irqs_off;
module_param(tx_irqs_off, bool, 0644);
MODULE_PARM_DESC(tx_irqs_off, "Block interrupts on the sending CPU for each character sent (default off: "
		 "the GPIO interrupt is shared by all CPUs, so that also delays edges being received)");
MODULE_PARM_DESC(rx_framing_errors, "Characters dropped because their stop bit was 0");

#define DRV_NAME "soft-uart"
#define TX_FIFO_SIZE 4096
#define TX_WAKEUP 256   /* wake writers when the queue drops below this */

struct soft_uart {
	struct tty_port port;
	struct gpio_desc *tx_pin, *rx_pin;
	int irq;
	long long bit_ns;   /* one bit time */

	spinlock_t tx_lock;
	DECLARE_KFIFO(tx_fifo, u8, TX_FIFO_SIZE);
	struct task_struct *tx_thread;
	wait_queue_head_t tx_wait;
	bool tx_busy;            /* a character is on the line */

	spinlock_t rx_lock;
	struct su_rx rx;
	struct hrtimer rx_timer;
};

static struct soft_uart su;
static struct tty_driver *su_driver;

static void su_set_baud(unsigned int baud)
{
	unsigned long flags;
	long long bit = DIV_ROUND_CLOSEST(NSEC_PER_SEC, baud);

	spin_lock_irqsave(&su.tx_lock, flags);
	spin_lock(&su.rx_lock);
	su.bit_ns = bit;
	spin_unlock(&su.rx_lock);
	spin_unlock_irqrestore(&su.tx_lock, flags);
}

/* ------------------------------------------------------------------ TX */

/* Busy-wait until the system clock reaches t (ns). */
static inline void su_wait_until(u64 t)
{
	while (ktime_get_ns() < t)
		cpu_relax();
}

/*
 * Set the TX pin at time t. Interrupts are held off only for the last `guard` ns before the
 * edge: an interrupt that comes earlier runs before the edge rather than across it (unless it
 * runs longer than the guard), and the RX edge interrupt, which can land on this CPU (the GPIO
 * bank interrupt can't be steered), waits at most `guard`, well within what the decoder takes.
 */
static inline void su_edge_at(u64 t, int v, u64 guard)
{
	unsigned long flags;

	if (guard)
		su_wait_until(t - guard);
	local_irq_save(flags);
	su_wait_until(t);
	gpiod_set_value(su.tx_pin, v);
	local_irq_restore(flags);
}

/*
 * One character: start bit, 8 data bits LSB first, stop bit. Each edge is placed at its own
 * absolute time, so a late edge doesn't move the ones after it. Preemption is off so no other
 * task runs here. tx_irqs_off holds interrupts off for the whole character instead, which
 * garbles whatever the display sends while we are still sending.
 */
static void su_tx_char(u8 c, u64 bit)
{
	unsigned long flags = 0;
	bool irqs_off = READ_ONCE(tx_irqs_off);
	u64 guard = irqs_off ? 0 : min_t(u64, READ_ONCE(tx_guard_ns), bit / 3);
	u64 t0;
	int i;

	preempt_disable();
	if (irqs_off)
		local_irq_save(flags);
	t0 = ktime_get_ns();
	gpiod_set_value(su.tx_pin, 0);
	for (i = 0; i < 8; i++)
		su_edge_at(t0 + (i + 1) * bit, (c >> i) & 1, guard);
	su_edge_at(t0 + 9 * bit, 1, guard);
	if (irqs_off)
		local_irq_restore(flags);
	preempt_enable();
	su_wait_until(t0 + 10 * bit);   /* the stop bit; a delay here only lengthens it */
}

static int su_tx_thread_fn(void *unused)
{
	while (!kthread_should_stop()) {
		unsigned long flags;
		bool got, wake;
		u64 bit;
		u8 c;

		wait_event_interruptible(su.tx_wait, !kfifo_is_empty(&su.tx_fifo) || kthread_should_stop());
		spin_lock_irqsave(&su.tx_lock, flags);
		got = kfifo_get(&su.tx_fifo, &c);
		su.tx_busy = got;
		wake = kfifo_len(&su.tx_fifo) < TX_WAKEUP;
		bit = su.bit_ns;
		spin_unlock_irqrestore(&su.tx_lock, flags);
		if (got)
			su_tx_char(c, bit);
		spin_lock_irqsave(&su.tx_lock, flags);
		su.tx_busy = false;
		spin_unlock_irqrestore(&su.tx_lock, flags);
		if (wake || !got)
			tty_port_tty_wakeup(&su.port);
		cond_resched();
	}
	return 0;
}

static ssize_t su_write(struct tty_struct *tty, const u8 *buf, size_t count)
{
	unsigned long flags;
	unsigned int n;

	spin_lock_irqsave(&su.tx_lock, flags);
	n = kfifo_in(&su.tx_fifo, buf, count);
	spin_unlock_irqrestore(&su.tx_lock, flags);
	if (n)
		wake_up(&su.tx_wait);
	return n;
}

static unsigned int su_write_room(struct tty_struct *tty)
{
	return kfifo_avail(&su.tx_fifo);
}

static unsigned int su_chars_in_buffer(struct tty_struct *tty)
{
	unsigned long flags;
	unsigned int n;

	spin_lock_irqsave(&su.tx_lock, flags);
	n = kfifo_len(&su.tx_fifo) + (su.tx_busy ? 1 : 0);
	spin_unlock_irqrestore(&su.tx_lock, flags);
	return n;
}

static void su_flush_buffer(struct tty_struct *tty)
{
	unsigned long flags;

	spin_lock_irqsave(&su.tx_lock, flags);
	kfifo_reset(&su.tx_fifo);
	spin_unlock_irqrestore(&su.tx_lock, flags);
	tty_port_tty_wakeup(&su.port);
}

/* ------------------------------------------------------------------ RX */

/* With rx_lock held */
static void su_rx_char(int c)
{
	if (c & SU_FRAMING) {
		rx_framing_errors++;
		return;
	}
	tty_insert_flip_char(&su.port, (u8)c, TTY_NORMAL);
	tty_flip_buffer_push(&su.port);
}

static irqreturn_t su_rx_edge_irq(int irq, void *data)
{
	long long now = ktime_get_ns();
	int level = gpiod_get_value(su.rx_pin);
	int started, c;

	spin_lock(&su.rx_lock);
	c = su_rx_edge(&su.rx, now, level, su.bit_ns, &started);
	if (c != SU_NONE)
		su_rx_char(c);
	if (started)   /* end the character 9.75 bits on, unless the next start bit comes first */
		hrtimer_start(&su.rx_timer, ns_to_ktime(su.rx.t0 + su.bit_ns * 39 / 4),
			      HRTIMER_MODE_ABS_HARD);
	spin_unlock(&su.rx_lock);
	return IRQ_HANDLED;
}

static enum hrtimer_restart su_rx_tick(struct hrtimer *t)
{
	enum hrtimer_restart ret = HRTIMER_NORESTART;
	unsigned long flags;

	spin_lock_irqsave(&su.rx_lock, flags);
	if (su.rx.active) {
		long long end = su.rx.t0 + su.bit_ns * 39 / 4;

		if (ktime_get_ns() >= end) {
			su_rx_char(su_rx_finish(&su.rx));
		} else {   /* the start was moved later on (soft_uart_rx.h): wait for the new end */
			hrtimer_set_expires(t, ns_to_ktime(end));
			ret = HRTIMER_RESTART;
		}
	}
	spin_unlock_irqrestore(&su.rx_lock, flags);
	return ret;
}

/* ------------------------------------------------------------------ tty */

static void su_set_termios(struct tty_struct *tty, const struct ktermios *old)
{
	unsigned int baud = tty_get_baud_rate(tty);

	if (!baud || baud > max_baud) {
		baud = old ? tty_termios_baud_rate(old) : 9600;
		if (!baud || baud > max_baud)
			baud = 9600;
	}
	/* 8N1 only, no flow control */
	tty->termios.c_cflag &= ~(CSIZE | PARENB | PARODD | CMSPAR | CSTOPB | CRTSCTS);
	tty->termios.c_cflag |= CS8;
	tty_termios_encode_baud_rate(&tty->termios, baud, baud);
	su_set_baud(baud);
}

static int su_activate(struct tty_port *port, struct tty_struct *tty)
{
	unsigned long flags;
	unsigned int baud = tty_termios_baud_rate(&tty->termios);

	su_set_baud(baud && baud <= max_baud ? baud : 9600);
	spin_lock_irqsave(&su.rx_lock, flags);
	memset(&su.rx, 0, sizeof(su.rx));
	spin_unlock_irqrestore(&su.rx_lock, flags);
	enable_irq(su.irq);
	return 0;
}

static void su_shutdown(struct tty_port *port)
{
	unsigned long flags;

	disable_irq(su.irq);
	hrtimer_cancel(&su.rx_timer);
	spin_lock_irqsave(&su.tx_lock, flags);
	kfifo_reset(&su.tx_fifo);   /* the thread finishes the character it is sending */
	spin_unlock_irqrestore(&su.tx_lock, flags);
}

static const struct tty_port_operations su_port_ops = {
	.activate = su_activate,
	.shutdown = su_shutdown,
};

static int su_install(struct tty_driver *driver, struct tty_struct *tty)
{
	return tty_port_install(&su.port, driver, tty);
}

static int su_open(struct tty_struct *tty, struct file *filp)
{
	return tty_port_open(tty->port, tty, filp);
}

static void su_close(struct tty_struct *tty, struct file *filp)
{
	tty_port_close(tty->port, tty, filp);
}

static void su_hangup(struct tty_struct *tty)
{
	tty_port_hangup(tty->port);
}

static const struct tty_operations su_ops = {
	.install = su_install,
	.open = su_open,
	.close = su_close,
	.hangup = su_hangup,
	.write = su_write,
	.write_room = su_write_room,
	.chars_in_buffer = su_chars_in_buffer,
	.flush_buffer = su_flush_buffer,
	.set_termios = su_set_termios,
};

/* ------------------------------------------------------------------ device */

static struct gpiod_lookup_table su_gpios = {
	.dev_id = DRV_NAME,
	.table = {
		GPIO_LOOKUP("", 0, "tx", GPIO_ACTIVE_HIGH),
		GPIO_LOOKUP("", 0, "rx", GPIO_ACTIVE_HIGH | GPIO_PULL_UP),
		{ },
	},
};

static int su_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device *tty_dev;
	unsigned int cpu;
	int ret;

	su.tx_pin = devm_gpiod_get(dev, "tx", GPIOD_OUT_HIGH);
	if (IS_ERR(su.tx_pin))
		return dev_err_probe(dev, PTR_ERR(su.tx_pin), "TX GPIO %u\n", tx_gpio);
	su.rx_pin = devm_gpiod_get(dev, "rx", GPIOD_IN);
	if (IS_ERR(su.rx_pin))
		return dev_err_probe(dev, PTR_ERR(su.rx_pin), "RX GPIO %u\n", rx_gpio);
	gpiod_set_consumer_name(su.tx_pin, "soft-uart TX");
	gpiod_set_consumer_name(su.rx_pin, "soft-uart RX");

	su.irq = gpiod_to_irq(su.rx_pin);
	if (su.irq < 0)
		return dev_err_probe(dev, su.irq, "no interrupt for RX GPIO %u\n", rx_gpio);
	ret = devm_request_irq(dev, su.irq, su_rx_edge_irq,
			       IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING | IRQF_NO_AUTOEN,
			       "soft-uart RX", &su);
	if (ret)
		return dev_err_probe(dev, ret, "RX interrupt\n");

	/* The sender runs on the last core, away from core 0, which takes the interrupts. */
	cpu = num_online_cpus() - 1;
	su.tx_thread = kthread_create(su_tx_thread_fn, NULL, "soft-uart-tx");
	if (IS_ERR(su.tx_thread))
		return dev_err_probe(dev, PTR_ERR(su.tx_thread), "TX thread\n");
	kthread_bind(su.tx_thread, cpu);
	wake_up_process(su.tx_thread);

	tty_dev = tty_port_register_device(&su.port, su_driver, 0, dev);
	if (IS_ERR(tty_dev)) {
		kthread_stop(su.tx_thread);
		return dev_err_probe(dev, PTR_ERR(tty_dev), "registering ttySOFT0\n");
	}
	dev_info(dev, "ttySOFT0: TX GPIO %u, RX GPIO %u, up to %u baud, sending on CPU %u\n",
		 tx_gpio, rx_gpio, max_baud, cpu);
	return 0;
}

static void su_remove(struct platform_device *pdev)
{
	tty_unregister_device(su_driver, 0);
	kthread_stop(su.tx_thread);
}

static struct platform_driver su_platform_driver = {
	.probe = su_probe,
	.remove = su_remove,
	.driver = { .name = DRV_NAME },
};

static struct platform_device *su_pdev;

static int __init su_init(void)
{
	int ret;

	if (max_baud < 300)
		max_baud = 300;
	spin_lock_init(&su.tx_lock);
	spin_lock_init(&su.rx_lock);
	INIT_KFIFO(su.tx_fifo);
	su.bit_ns = DIV_ROUND_CLOSEST(NSEC_PER_SEC, 9600);
	init_waitqueue_head(&su.tx_wait);
	hrtimer_init(&su.rx_timer, CLOCK_MONOTONIC, HRTIMER_MODE_ABS_HARD);
	su.rx_timer.function = su_rx_tick;
	tty_port_init(&su.port);
	su.port.ops = &su_port_ops;

	su_driver = tty_alloc_driver(1, TTY_DRIVER_REAL_RAW | TTY_DRIVER_DYNAMIC_DEV);
	if (IS_ERR(su_driver)) {
		ret = PTR_ERR(su_driver);
		goto err_port;
	}
	su_driver->driver_name = "soft_uart";
	su_driver->name = "ttySOFT";
	su_driver->major = 0;
	su_driver->minor_start = 0;
	su_driver->type = TTY_DRIVER_TYPE_SERIAL;
	su_driver->subtype = SERIAL_TYPE_NORMAL;
	su_driver->init_termios = tty_std_termios;
	su_driver->init_termios.c_cflag = B9600 | CS8 | CREAD | HUPCL | CLOCAL;
	su_driver->init_termios.c_ispeed = 9600;
	su_driver->init_termios.c_ospeed = 9600;
	tty_set_operations(su_driver, &su_ops);
	ret = tty_register_driver(su_driver);
	if (ret)
		goto err_driver;

	su_gpios.table[0].key = gpio_chip;
	su_gpios.table[0].chip_hwnum = tx_gpio;
	su_gpios.table[1].key = gpio_chip;
	su_gpios.table[1].chip_hwnum = rx_gpio;
	gpiod_add_lookup_table(&su_gpios);

	ret = platform_driver_register(&su_platform_driver);
	if (ret)
		goto err_lookup;
	su_pdev = platform_device_register_simple(DRV_NAME, PLATFORM_DEVID_NONE, NULL, 0);
	if (IS_ERR(su_pdev)) {
		ret = PTR_ERR(su_pdev);
		goto err_platform;
	}
	return 0;

err_platform:
	platform_driver_unregister(&su_platform_driver);
err_lookup:
	gpiod_remove_lookup_table(&su_gpios);
	tty_unregister_driver(su_driver);
err_driver:
	tty_driver_kref_put(su_driver);
err_port:
	tty_port_destroy(&su.port);
	return ret;
}

static void __exit su_exit(void)
{
	platform_device_unregister(su_pdev);
	platform_driver_unregister(&su_platform_driver);
	gpiod_remove_lookup_table(&su_gpios);
	tty_unregister_driver(su_driver);
	tty_driver_kref_put(su_driver);
	tty_port_destroy(&su.port);
}

module_init(su_init);
module_exit(su_exit);

MODULE_DESCRIPTION("Bit-banged serial port on two GPIOs (/dev/ttySOFT0)");
MODULE_LICENSE("GPL");
