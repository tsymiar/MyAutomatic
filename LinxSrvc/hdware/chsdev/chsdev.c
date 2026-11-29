#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/kdev_t.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#define DEVICE_NUMBER 1 //设备数量
#define DEVICE_SNAME "stachardevice" //静态名称
#define DEVICE_DNAME "dynchardevice" //动态名称
#define DEVICE_MINOR_NUMBER 0 //动态请求的第一个次设备号
#define DEVICE_CLASS_NAME "chs_dev_class" //创建的类名称
#define DEVICE_NODE_NAME "chars-node"     //创建的节点名称

static struct cdev cdev;
static struct class* class;
static struct device* device;
static dev_t devNo;
static int majNo = 234, minNo;
static char chsDat[1024];
static DEFINE_MUTEX(chsDat_lock);

module_param(majNo, int, S_IRUSR);   //主设备号
module_param(minNo, int, S_IRUSR);   //次设备号

long chs_dev_ioctl(struct file*, unsigned int, unsigned long);

static ssize_t chs_dev_read(struct file* flip, char* buf, size_t len, loff_t* off)
{
    size_t count;

    if (len < sizeof(int)) {
        return -EINVAL;
    }

    count = min(len, sizeof(int));
    mutex_lock(&chsDat_lock);
    if (copy_to_user(buf, chsDat, count)) {
        mutex_unlock(&chsDat_lock);
        return -EFAULT;
    }
    mutex_unlock(&chsDat_lock);

    printk("chs_dev_read len = %zu.\n", count);
    return count;
}

static ssize_t chs_dev_write(struct file* flip, const char* buf, size_t len, loff_t* off)
{
    size_t count;

    if (len < sizeof(int)) {
        return -EINVAL;
    }

    count = min(len, sizeof(int));
    mutex_lock(&chsDat_lock);
    if (copy_from_user(chsDat, buf, count)) {
        mutex_unlock(&chsDat_lock);
        return -EFAULT;
    }
    chsDat[count] = '\0';
    mutex_unlock(&chsDat_lock);

    printk("chs_dev_write [%s].\n", chsDat);
    return count;
}

static int chs_dev_open(struct inode* inode, struct file* file)
{
    printk("chs_dev_open!\n");
    return 0;
}

static int chs_dev_close(struct inode* inode, struct file* file)
{
    printk("chs_dev_close!\n");
    return 0;
}

long chs_dev_ioctl(struct file* flip, unsigned int cmd, unsigned long arg)
{
    printk("chs_dev_ioctl cmd is %u, arg = %lu!\n", cmd, arg);
    switch (cmd) {
    case 0:
    case 1:
        break;
    default:
        return -ENOTTY;
    }
    return 0;
}

struct file_operations chs_dev_ops = {
    .owner = THIS_MODULE,
    .read = chs_dev_read,
    .write = chs_dev_write,
    .open = chs_dev_open,
    .release = chs_dev_close,
    .unlocked_ioctl = chs_dev_ioctl,
};

static int __init device_init(void)
{
    int stat;

    if (majNo)  //传入了主设备号用静态的方法
    {
        printk("devNo %d:%d\n", majNo, minNo);  //主、次设备号
        devNo = MKDEV(majNo, minNo);   //主次设备号合成一个dev_t类型
        stat = register_chrdev_region(devNo, DEVICE_NUMBER, DEVICE_SNAME); //静态分配
        if (stat < 0) {
            printk("register_chs_dev_region error!\n");
            return stat;
        }
        printk("register_chs_dev_region ok!\n");
    } else   //没有传入主设备号用动态的方法
    {
        stat = alloc_chrdev_region(&devNo, DEVICE_MINOR_NUMBER, DEVICE_NUMBER, DEVICE_DNAME); //动态分配
        if (stat < 0) {
            printk("alloc_chs_dev_region error!\n");
            return stat;
        }
        printk("alloc_chs_dev_region ok!\n");
        majNo = MAJOR(devNo); //从dev_t中分离出主设备号
        minNo = MINOR(devNo); //从dev_t中分离出次设备号
        printk("devNo = (%d", majNo);
        printk(", %d)\n", minNo);
    }

    cdev_init(&cdev, &chs_dev_ops); //初始化cdev
    cdev.owner = THIS_MODULE;
    stat = cdev_add(&cdev, devNo, DEVICE_NUMBER); //注册到内核
    if (stat < 0) {
        printk("cdev_add error!\n");
        goto err_unregister_region;
    }

    //注册类
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0)
    class = class_create(DEVICE_CLASS_NAME);
#else
    class = class_create(THIS_MODULE, DEVICE_CLASS_NAME);
#endif
    if (IS_ERR(class)) {
        stat = PTR_ERR(class);
        printk("class_create error!\n");
        goto err_cdev_del;
    }

    device = device_create(class, NULL, devNo, NULL, DEVICE_NODE_NAME); //注册设备
    if (IS_ERR(device)) {
        stat = PTR_ERR(device);
        printk("device_create error!\n");
        goto err_class_destroy;
    }

    return 0;

err_class_destroy:
    class_destroy(class);
err_cdev_del:
    cdev_del(&cdev);
err_unregister_region:
    unregister_chrdev_region(devNo, DEVICE_NUMBER);
    return stat;
}

static void __exit device_exit(void)
{
    cdev_del(&cdev); //注销cdev
    unregister_chrdev_region(devNo, DEVICE_NUMBER); //申请几个注销几个
    device_destroy(class, devNo); //注销设备
    class_destroy(class); //注销类
    printk("unregister_chs_dev_region ok!\n");
}

module_init(device_init);
module_exit(device_exit);

MODULE_LICENSE("GPL");
