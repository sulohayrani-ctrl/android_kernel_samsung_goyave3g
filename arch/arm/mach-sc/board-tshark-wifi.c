/*
 * Copyright (C) 2012 Spreadtrum Communications Inc.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

#include <asm/mach-types.h>
#include <asm/gpio.h>
#include <asm/io.h>
#include <linux/platform_device.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/skbuff.h>
#include <linux/wlan_plat.h>
#include <mach/board.h>
#include <mach/hardware.h>
#include <mach/irqs.h>
#include <linux/regulator/consumer.h>
#include <mach/regulator.h>
#include <linux/export.h>
#include <linux/clk.h>
#include <linux/fs.h>
#include <linux/mmc/host.h>
#include <linux/mmc/sdhci.h>


#define WLAN_STATIC_SCAN_BUF0		5
#define WLAN_STATIC_SCAN_BUF1		6
#define WLAN_STATIC_DHD_INFO_BUF	7
#define WLAN_SCAN_BUF_SIZE		(64 * 1024)
#define WLAN_DHD_INFO_BUF_SIZE	(16 * 1024)
#define PREALLOC_WLAN_SEC_NUM		4
#define PREALLOC_WLAN_BUF_NUM		160
#define PREALLOC_WLAN_SECTION_HEADER	24
#define WLAN_SECTION_SIZE_0	(PREALLOC_WLAN_BUF_NUM * 128)
#define WLAN_SECTION_SIZE_1	(PREALLOC_WLAN_BUF_NUM * 128)
#define WLAN_SECTION_SIZE_2	(PREALLOC_WLAN_BUF_NUM * 512)
#define WLAN_SECTION_SIZE_3	(PREALLOC_WLAN_BUF_NUM * 1024)
#define DHD_SKB_HDRSIZE			336
#define DHD_SKB_1PAGE_BUFSIZE	((PAGE_SIZE*1)-DHD_SKB_HDRSIZE)
#define DHD_SKB_2PAGE_BUFSIZE	((PAGE_SIZE*2)-DHD_SKB_HDRSIZE)
#define DHD_SKB_4PAGE_BUFSIZE	((PAGE_SIZE*4)-DHD_SKB_HDRSIZE)
#define WLAN_SKB_BUF_NUM	17

static struct mmc_host * wlan_mmc = NULL;

static int wlan_device_cd = 0; /* WIFI virtual 'card detect' status */
static int wlan_device_power_state;
static int wlan_device_reset_state;
static void (*wifi_status_cb)(int card_present, void *dev_id);
static void *wifi_status_cb_devid;
static struct regulator *wlan_regulator_18 = NULL;

int wlan_device_power(int on);
int wlan_device_reset(int on);
int wlan_device_set_carddetect(int on);
static int wlan_ldo_enable(void);
static int wlan_clk_init(void);

static struct sk_buff *wlan_static_skb[WLAN_SKB_BUF_NUM];

struct wlan_mem_prealloc {
	void *mem_ptr;
	unsigned long size;
};

static struct wlan_mem_prealloc wlan_mem_array[PREALLOC_WLAN_SEC_NUM] = {
	{ NULL, (WLAN_SECTION_SIZE_0 + PREALLOC_WLAN_SECTION_HEADER) },
	{ NULL, (WLAN_SECTION_SIZE_1 + PREALLOC_WLAN_SECTION_HEADER) },
	{ NULL, (WLAN_SECTION_SIZE_2 + PREALLOC_WLAN_SECTION_HEADER) },
	{ NULL, (WLAN_SECTION_SIZE_3 + PREALLOC_WLAN_SECTION_HEADER) }
};

void *wlan_static_scan_buf0;
void *wlan_static_scan_buf1;
void *wlan_static_dhd_info_buf;

static void *wifi_mem_prealloc(int section, unsigned long size)
{
	if (section == PREALLOC_WLAN_SEC_NUM)
		return wlan_static_skb;
	if (section == WLAN_STATIC_SCAN_BUF0)
		return wlan_static_scan_buf0;
	if (section == WLAN_STATIC_SCAN_BUF1)
		return wlan_static_scan_buf1;

	if (section == WLAN_STATIC_DHD_INFO_BUF) {
		if (size > WLAN_DHD_INFO_BUF_SIZE) {
			pr_err("request DHD_INFO size(%lu) is bigger than static size(%d).\n", size, WLAN_DHD_INFO_BUF_SIZE);
			return NULL;
		}
		return wlan_static_dhd_info_buf;
	}

	if ((section < 0) || (section > PREALLOC_WLAN_SEC_NUM))
		return NULL;

	if (wlan_mem_array[section].size < size)
		return NULL;

	return wlan_mem_array[section].mem_ptr;
}

int __init init_wifi_mem(void)
{
	int i;

	for (i = 0; i < 8; i++) {
		wlan_static_skb[i] = dev_alloc_skb(DHD_SKB_1PAGE_BUFSIZE);
		if (!wlan_static_skb[i])
			goto err;
	}

	for (; i < 16; i++) {
		wlan_static_skb[i] = dev_alloc_skb(DHD_SKB_2PAGE_BUFSIZE);
		if (!wlan_static_skb[i])
			goto err;
	}

	wlan_static_skb[i] = dev_alloc_skb(DHD_SKB_4PAGE_BUFSIZE);
	if (!wlan_static_skb[i])
		goto err;

	for (i = 0; i < PREALLOC_WLAN_SEC_NUM; i++) {
		wlan_mem_array[i].mem_ptr =
		    kmalloc(wlan_mem_array[i].size, GFP_KERNEL);

		if (!wlan_mem_array[i].mem_ptr)
			goto err;
	}

	wlan_static_scan_buf0 = kmalloc(WLAN_SCAN_BUF_SIZE, GFP_KERNEL);
	if (!wlan_static_scan_buf0)
		goto err;

	wlan_static_scan_buf1 = kmalloc(WLAN_SCAN_BUF_SIZE, GFP_KERNEL);
	if (!wlan_static_scan_buf1)
		goto err;

	wlan_static_dhd_info_buf = kmalloc(WLAN_DHD_INFO_BUF_SIZE, GFP_KERNEL);
	if (!wlan_static_dhd_info_buf)
		goto err;

	printk(KERN_INFO"%s: WIFI MEM Allocated\n", __func__);
	return 0;

err:
	pr_err("Failed to allocate memory for WLAN\n");
	for (i = 0; i < WLAN_SKB_BUF_NUM; i++) {
		dev_kfree_skb(wlan_static_skb[i]);
		wlan_static_skb[i] = NULL;
	}
	for (i = 0; i < PREALLOC_WLAN_SEC_NUM; i++) {
		kfree(wlan_mem_array[i].mem_ptr);
		wlan_mem_array[i].mem_ptr = NULL;
	}
	kfree(wlan_static_scan_buf0);
	wlan_static_scan_buf0 = NULL;
	kfree(wlan_static_scan_buf1);
	wlan_static_scan_buf1 = NULL;
	kfree(wlan_static_dhd_info_buf);
	wlan_static_dhd_info_buf = NULL;

	return -ENOMEM;
}

/* Control the BT_VDDIO and WLAN_VDDIO
Always power on  According to spec
*/
static int wlan_ldo_enable(void)
{
	int err;

#ifdef CONFIG_ARCH_SCX35
	/*temp config for clk_aux0, waiting for SC8830 pin config*/
	__raw_writel(0x0101, SPRD_PIN_BASE + 0x0400);
	wlan_regulator_18 = regulator_get(NULL, "vdd18");
#else
	wlan_regulator_18 = regulator_get(NULL, "vddsd1");
#endif

	if (IS_ERR(wlan_regulator_18)) {
		err = PTR_ERR(wlan_regulator_18);
		pr_err("can't get wlan 1.8V regulator: %d\n", err);
		wlan_regulator_18 = NULL;
		return err;
	}

	err = regulator_set_voltage(wlan_regulator_18,1800000,1800000);
	if (err){
		pr_err("can't set wlan to 1.8V: %d\n", err);
		goto err_put;
	}

	err = regulator_set_mode(wlan_regulator_18, REGULATOR_MODE_STANDBY);
	if (err) {
		pr_err("can't set wlan regulator mode: %d\n", err);
		goto err_put;
	}

	err = regulator_enable(wlan_regulator_18);
	if (err) {
		pr_err("can't enable wlan 1.8V regulator: %d\n", err);
		goto err_put;
	}
	return 0;

err_put:
	regulator_put(wlan_regulator_18);
	wlan_regulator_18 = NULL;
	return err;
}

static int wlan_clk_init(void)
{
	struct clk *wlan_clk;
	struct clk *clk_parent;
	int err;
/*8825ea/openphone use aux0 garda use aux1*/
#ifdef CONFIG_MACH_GARDA
	wlan_clk = clk_get(NULL, "clk_aux1");
#else
	wlan_clk = clk_get(NULL, "clk_aux0");
#endif
	if (IS_ERR(wlan_clk)) {
		err = PTR_ERR(wlan_clk);
		pr_err("clock: failed to get Wi-Fi clock: %d\n", err);
		return err;
	}

	clk_parent = clk_get(NULL, "ext_32k");
	if (IS_ERR(clk_parent)) {
		err = PTR_ERR(clk_parent);
		pr_err("failed to get parent ext_32k: %d\n", err);
		goto err_put_clk;
	}

	err = clk_set_parent(wlan_clk, clk_parent);
	if (err) {
		pr_err("failed to set Wi-Fi clock parent: %d\n", err);
		goto err_put_parent;
	}

	err = clk_set_rate(wlan_clk, 32000);
	if (err) {
		pr_err("failed to set Wi-Fi clock rate: %d\n", err);
		goto err_put_parent;
	}

	err = clk_prepare_enable(wlan_clk);
	if (err) {
		pr_err("failed to enable Wi-Fi clock: %d\n", err);
		goto err_put_parent;
	}

	clk_put(clk_parent);
	return 0;

err_put_parent:
	clk_put(clk_parent);
err_put_clk:
	clk_put(wlan_clk);
	return err;
}

extern void mmc_ctrl_power(struct mmc_host *host, bool onoff);
void wlan_set_mmchost(struct mmc_host *mmc)
{
	if(wlan_mmc == NULL){
		wlan_mmc = mmc;
	}
	else
		printk("%s, fail to get mmc_host for wlan\n",__FUNCTION__);
}
EXPORT_SYMBOL(wlan_set_mmchost);

int wlan_device_power(int on)
{
	int ret;

	pr_info("%s:%d \n", __func__, on);

	ret = gpio_direction_output(GPIO_WIFI_SHUTDOWN, 0);
	if (ret) {
		pr_err("failed to set Wi-Fi power GPIO: %d\n", ret);
		return ret;
	}

	if (on) {
		mdelay(10);
		ret = gpio_direction_output(GPIO_WIFI_SHUTDOWN, 1);
		if (ret) {
			pr_err("failed to enable Wi-Fi power GPIO: %d\n", ret);
			return ret;
		}
		mdelay(200);
	}

	wlan_device_power_state = on;
	
	// WLAN SDIO init CLK Patch
	if(wlan_mmc){
		mmc_ctrl_power(wlan_mmc,on);
	}
	return 0;
}

int wlan_device_reset(int on)
{
	pr_info("%s: do nothing\n", __func__);
	wlan_device_reset_state = on;
	return 0;
}


int wlan_device_status_register(
		void (*callback)(int card_present, void *dev_id),
		void *dev_id)
{
	if (wifi_status_cb)
		return -EAGAIN;
	wifi_status_cb = callback;
	wifi_status_cb_devid = dev_id;
	return 0;
}

EXPORT_SYMBOL(wlan_device_status_register);

static __used unsigned int wlan_device_status(struct device *dev)
{
	return wlan_device_cd;
}

int wlan_device_set_carddetect(int val)
{
	pr_info("%s: %d\n", __func__, val);

	if(wlan_mmc) {
		mmc_detect_change(wlan_mmc, 0);
	} else {
		pr_info("%s  wlan_mmc is null,carddetect failed \n ",__func__);
	}
	return 0;
}

static struct wifi_platform_data wlan_device_control = {
	.set_power      = wlan_device_power,
	.set_reset      = wlan_device_reset,
	.set_carddetect = wlan_device_set_carddetect,
	.mem_prealloc	= wifi_mem_prealloc,
};

static struct resource wlan_resources[] = {
#ifdef CONFIG_WLAN_SDIO
	[0] = {
		.start  = SPRD_SDIO1_PHYS,
		.end    = SPRD_SDIO1_PHYS + SZ_4K - 1,
		.flags  = IORESOURCE_MEM,
	},
#else
	[0] = {
		.start  = SPRD_SPI0_PHYS,
		.end    = SPRD_SPI0_PHYS + SZ_4K - 1,
		.flags  = IORESOURCE_MEM,
	},
#endif
	[1] = {
		.name = "bcmdhd_wlan_irq",
		.flags  = IORESOURCE_IRQ | IORESOURCE_IRQ_HIGHLEVEL \
					| IORESOURCE_IRQ_SHAREABLE | IRQF_NO_SUSPEND,
	},
};

static struct platform_device sprd_wlan_device = {
	.name   = "bcmdhd_wlan",
	.id     = 1,
	.dev    = {
		.platform_data = &wlan_device_control,
	},
	.resource	= wlan_resources,
	.num_resources	= ARRAY_SIZE(wlan_resources),
};

static int __init wlan_device_init(void)
{
	int ret;
	int irq;

	ret = init_wifi_mem();
	if (ret)
		return ret;

	ret = wlan_ldo_enable();
	if (ret)
		return ret;

	ret = wlan_clk_init();
	if (ret)
		return ret;

	ret = gpio_request(GPIO_WIFI_IRQ, "oob_irq");
	if (ret) {
		pr_err("failed to request Wi-Fi IRQ GPIO: %d\n", ret);
		return ret;
	}

	ret = gpio_direction_input(GPIO_WIFI_IRQ);
	if (ret) {
		pr_err("failed to configure Wi-Fi IRQ GPIO: %d\n", ret);
		goto err_free_irq;
	}

	irq = gpio_to_irq(GPIO_WIFI_IRQ);
	if (irq < 0) {
		pr_err("failed to map Wi-Fi IRQ GPIO\n");
		ret = -EINVAL;
		goto err_free_irq;
	}
	wlan_resources[1].start = irq;
	wlan_resources[1].end = irq;

	ret = gpio_request(GPIO_WIFI_SHUTDOWN, "wifi_pwd");
	if (ret) {
		pr_err("failed to request Wi-Fi power GPIO: %d\n", ret);
		goto err_free_irq;
	}

	ret = gpio_direction_output(GPIO_WIFI_SHUTDOWN, 0);
	if (ret) {
		pr_err("failed to configure Wi-Fi power GPIO: %d\n", ret);
		goto err_free_power;
	}

	ret = platform_device_register(&sprd_wlan_device);
	if (ret) {
		pr_err("failed to register Wi-Fi platform device: %d\n", ret);
		goto err_free_power;
	}

	return 0;

err_free_power:
	gpio_free(GPIO_WIFI_SHUTDOWN);
err_free_irq:
	gpio_free(GPIO_WIFI_IRQ);
	return ret;
}

late_initcall(wlan_device_init);

//MODULE_DESCRIPTION("Broadcomm wlan driver");
//MODULE_LICENSE("GPL");

