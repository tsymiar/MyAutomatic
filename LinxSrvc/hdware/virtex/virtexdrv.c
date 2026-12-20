#include <linux/init.h>
#include <linux/module.h>
#include <linux/fs.h>
#include <linux/kdev_t.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/uaccess.h>
#include <linux/slab.h>
#include <linux/poll.h>
#include <linux/version.h>
#include <linux/interrupt.h>
#include <linux/types.h>
#include <linux/atomic.h>
#include <linux/capability.h>
#include <linux/wait.h>

#define DEVICE_NUMBER 1                     //设备数量
#define DEVICE_SNAME "stachardevice"        //静态名称
#define DEVICE_DNAME "dynchardevice"        //动态名称
#define DEVICE_MINOR_NUMBER 0               //动态请求的第一个次设备号
#define DEVICE_CLASS_NAME "virtex_dev_class" //创建的类名称
#define DEVICE_NODE_NAME "virtexdma0"       //创建的节点名称
#define MAX_QUEUE_LEN 64

typedef struct tagDdrBar {
    dma_addr_t busAddr;
    phys_addr_t phyAddr;
    phys_addr_t winSize;
} DdrBar;

typedef struct tagVirtex {
    uint32_t offset; // register offset
    uint32_t val;    // register val
} Virtex;

typedef struct StUsrMsg {
    struct StUsrMsg* next;
    union {
        DdrBar bar;
        Virtex tex;
    } msg;
    uint64_t isize;
    uint32_t notify;
    uint32_t ddrOk;
    uint32_t chan;
} ST_UsrMsg;

typedef struct Queue {
    ST_UsrMsg* head;
    ST_UsrMsg* tail;
} Queue;

// 队列初始化
static inline void msg_init(Queue* q)
{
    q->head = q->tail = NULL;
}

// 队列长度
static int msg_size(Queue* q)
{
    int sz = 0;
    ST_UsrMsg* msg = q->head;
    for (; msg; msg = msg->next)
        sz++;
    return sz;
}

// 获取队首元素
static ST_UsrMsg* msg_front(Queue* q)
{
    return (q && q->head) ? q->head : NULL;
}

// 入队
static int msg_push(Queue* q, ST_UsrMsg msg)
{
    ST_UsrMsg* st;
    if (msg_size(q) >= MAX_QUEUE_LEN)
        return -EAGAIN;
    st = kmalloc(sizeof(*st), GFP_ATOMIC);
    if (!st)
        return -ENOMEM;
    *st = msg;
    st->next = NULL;
    if (!q->tail)
        q->head = q->tail = st;
    else {
        q->tail->next = st;
        q->tail = st;
    }
    return 0;
}

// 弹出队首
static void msg_pop(Queue* q)
{
    ST_UsrMsg* next = NULL;
    if (!q || !q->head) return;
    next = q->head->next;
    kfree(q->head);
    q->head = next;
    if (!q->head) q->tail = NULL;
}

// 队列释放
static void msg_deinit(Queue* q)
{
    ST_UsrMsg* msg = q->head;
    while (msg) {
        ST_UsrMsg* next = msg->next;
        kfree(msg);
        msg = next;
    }
    q->head = q->tail = NULL;
}

static struct cdev g_cdev;
static struct class* g_class = NULL;
static struct device* g_device = NULL;
static dev_t g_devNo;
static int g_majId = 0x123, g_minid;
static Queue g_queue;
/* Protects g_queue against concurrent read()/write() */
static DEFINE_SPINLOCK(g_queue_lock);
/* Protects g_msg_user against concurrent read()/write()/ioctl() */
static DEFINE_MUTEX(g_state_lock);
static ST_UsrMsg g_msg_user;
static atomic_t ev_ok = ATOMIC_INIT(0);
static atomic_t g_ddrOk = ATOMIC_INIT(0);
static struct tasklet_struct virtex_tasklet;
static DECLARE_WAIT_QUEUE_HEAD(select_waitq);

module_param(g_majId, int, S_IRUSR); //主设备号
module_param(g_minid, int, S_IRUSR); //次设备号

enum {
    VIRTEX_SOFTIRQ = 0x30,
};

void virtex_softirq_raise(void);

// 设置中断
static void set_notify(uint32_t* notify, char last)
{
    uint32_t status = last ? 1 : 0;
    mutex_lock(&g_state_lock);
    *notify |= ((status << 31) | g_msg_user.chan);
    mutex_unlock(&g_state_lock);
}

// 设置通道
static int set_chan(uint32_t* chan)
{
    uint32_t value = 0, offset;
    if (*chan == 0 || (*chan & (*chan - 1)) != 0)
        return -EINVAL;
    offset = *chan;
    while ((offset >>= 1) != 0)
        value++;
    *chan = value;
    return 0;
}

static ssize_t virtex_dev_read(struct file* flip, char* buf, size_t len, loff_t* off)
{
    ST_UsrMsg* msg = NULL;
    uint32_t notify = 0;
    int queued = 0;
    int ret;

    if (len < sizeof(ST_UsrMsg))
        return -EINVAL;

    if (!(flip->f_flags & O_NONBLOCK)) {
        ret = wait_event_interruptible(select_waitq, atomic_read(&ev_ok));
        if (ret)
            return ret;
        atomic_set(&ev_ok, 0);
    }

    {
        unsigned long flags;
        spin_lock_irqsave(&g_queue_lock, flags);
        msg = msg_front(&g_queue);
        if (msg) {
            // read before pop frees the node
            notify = msg->notify;
            msg_pop(&g_queue);
            queued = msg_size(&g_queue);
        }
        spin_unlock_irqrestore(&g_queue_lock, flags);
    }
    if (!msg)
        return (flip->f_flags & O_NONBLOCK) ? -EAGAIN : 0;

#ifdef CONFIG_KNL_TO_USR
    {
        ST_UsrMsg snapshot;
        mutex_lock(&g_state_lock);
        snapshot = g_msg_user;
        mutex_unlock(&g_state_lock);
        if (copy_to_user(buf, &snapshot, sizeof(snapshot)))
            return -EFAULT;
    }
#endif
    printk("virtex_dev_read [%08x, %zu, %u, queued=%d].\n", flip->f_flags, len, notify, queued);
    return sizeof(ST_UsrMsg);
}

static ssize_t virtex_dev_write(struct file* flip, const char* buf, size_t len, loff_t* off)
{
    ST_UsrMsg snapshot;
    int ret;

    if (len < sizeof(ST_UsrMsg))
        return -EINVAL;

    mutex_lock(&g_state_lock);
#ifdef CONFIG_USR_TO_KNL
    if (copy_from_user(&g_msg_user, buf, sizeof(ST_UsrMsg))) {
        mutex_unlock(&g_state_lock);
        return -EFAULT;
    }
#endif
    snapshot = g_msg_user;
    mutex_unlock(&g_state_lock);

    printk("virtex_dev_write [val=%u,bus=0x%llx,phy=0x%llx,size=%llu].\n",
        snapshot.msg.tex.val, snapshot.msg.bar.busAddr, snapshot.msg.bar.phyAddr, snapshot.msg.bar.winSize);
    {
        unsigned long flags;
        spin_lock_irqsave(&g_queue_lock, flags);
        ret = msg_push(&g_queue, snapshot);
        spin_unlock_irqrestore(&g_queue_lock, flags);
    }
    if (ret)
        return ret;
    return sizeof(ST_UsrMsg);
}

static int virtex_dev_open(struct inode* inode, struct file* file)
{
    printk("virtex_dev_open!\n");
    return 0;
}

static int virtex_dev_close(struct inode* inode, struct file* file)
{
    printk("virtex_dev_close!\n");
    return 0;
}

// poll/select支持
static unsigned int virtex_dev_select_poll(struct file* flip, struct poll_table_struct* wait)
{
    unsigned int mask = 0;
    int queued;
    unsigned long flags;

    poll_wait(flip, &select_waitq, wait);
    spin_lock_irqsave(&g_queue_lock, flags);
    queued = msg_size(&g_queue);
    spin_unlock_irqrestore(&g_queue_lock, flags);
    if (atomic_read(&ev_ok) || queued > 0)
        mask |= POLLIN | POLLRDNORM;
    mutex_lock(&g_state_lock);
    if (g_msg_user.chan && atomic_read(&g_ddrOk) > 0 && g_msg_user.ddrOk == 0)
        mask |= POLLOUT;
    mutex_unlock(&g_state_lock);
    printk("virtex_dev_select_poll:%d mask=%08x\n", __LINE__, mask);
    return mask;
}

static int virtex_dev_mmap(struct file* flip, struct vm_area_struct* vm)
{
    printk("virtex_dev_mmap:%d flag=%08x\n", __LINE__, flip->f_flags);
    return -ENODEV;
}

static long virtex_dev_ioctl(struct file* flip, unsigned int cmd, unsigned long arg)
{
    unsigned long value = 0;
    uint32_t notify = 0;
    Virtex virt = { 0 };
    int ret = 0;

    switch (cmd) {
    case _IO('V', 0x10): // virtex_get_write_notify
        set_notify(&notify, 0);
        if (copy_to_user((void __user*)arg, &notify, sizeof(uint32_t)))
            return -EFAULT;
        printk("virtex_dev_ioctl:%d 0x%08x, notify=0x%x\n", __LINE__, cmd, notify);
        break;
    case _IO('V', 0x11): // virtex_get_read_notify
        mutex_lock(&g_state_lock);
        notify = g_msg_user.notify;
        mutex_unlock(&g_state_lock);
        if (copy_to_user((void __user*)arg, &notify, sizeof(notify)))
            return -EFAULT;
        break;
    case _IO('V', 0x12): // virtex_get_data_bar
        break;
    case _IO('V', 0x13): // write_reg
        if (!capable(CAP_SYS_ADMIN))
            return -EPERM;
        if (copy_from_user(&virt, (void __user*)arg, sizeof(Virtex)))
            return -EFAULT;
        mutex_lock(&g_state_lock);
        switch (virt.offset) {
        case 0x4:
        case 0x1004:
            printk("virtex_dev_ioctl:%d 0x%08x, 0x%08x, 0x%08x, soft reset\n", __LINE__, cmd, virt.offset, virt.val);
            break;
        case 0x1010: /*DDR open*/
            g_msg_user.ddrOk = virt.val;
            if (g_msg_user.ddrOk > 0)
                atomic_inc(&g_ddrOk);
            printk("virtex_dev_ioctl:%d 0x%08x, 0x%08x, ddr is ok=0x%08x\n", __LINE__, cmd, virt.offset, g_msg_user.ddrOk);
            break;
        case 0x1014: /*single channel enable*/
            ret = set_chan(&virt.val);
            if (ret == 0)
                g_msg_user.chan = virt.val;
            printk("virtex_dev_ioctl:%d 0x%08x, 0x%08x, set chan=0x%08x\n", __LINE__, cmd, virt.offset, g_msg_user.chan);
            break;
        case 0x100c:
            g_msg_user.isize |= (uint64_t)virt.val >> 16;
            printk("virtex_dev_ioctl:%d 0x%08x, offset=0x%x, low_size=0x%llx\n", __LINE__, cmd, virt.offset, g_msg_user.isize);
            break;
        case 0x10fc:
            g_msg_user.isize |= (uint64_t)virt.val << 14;
            printk("virtex_dev_ioctl:%d 0x%08x, offset=0x%x, high_size=0x%llx\n", __LINE__, cmd, virt.offset, g_msg_user.isize);
            break;
        case 0x105c:
        case 0x1050: // simulator data register enable
            printk("virtex_dev_ioctl:%d 0x%08x, offset=0x%x, value=0x%x\n", __LINE__, cmd, virt.offset, virt.val);
            break;
        default:
            printk("virtex_dev_ioctl:%d 0x%08x, 0x%08x, 0x%08x, not impl\n", __LINE__, cmd, virt.offset, virt.val);
            ret = -EINVAL;
            break;
        }
        mutex_unlock(&g_state_lock);
        break;
    case _IO('V', 0x14): // read_reg
        if (copy_from_user(&virt, (void __user*)arg, sizeof(Virtex)))
            return -EFAULT;
        mutex_lock(&g_state_lock);
        switch (virt.offset) {
        case 0:
        case 0x1000: // version
            value = 0x12345;
            if (copy_to_user((void __user*)arg, &value, sizeof(uint32_t)))
                ret = -EFAULT;
            printk("virtex_dev_ioctl:%d 0x%08x, offset=0x%x, version=%08lx\n", __LINE__, cmd, virt.offset, value);
            break;
        case 0x100: // dma ok
            printk("virtex_dev_ioctl:%d 0x%08x, offset=0x%x, dma ok\n", __LINE__, cmd, virt.offset);
            break;
        case 0x118: // interrupt size;
            if (g_msg_user.isize > U32_MAX) {
                ret = -ERANGE;
            } else {
                virt.val = (uint32_t)g_msg_user.isize;
                if (copy_to_user((void __user*)arg, &virt, sizeof(Virtex)))
                    ret = -EFAULT;
            }
            printk("virtex_dev_ioctl:%d 0x%08x, offset=0x%x, size=0x%llx, err=%d\n",
                __LINE__, cmd, virt.offset, (unsigned long long)g_msg_user.isize, ret);
            break;
        case 0x104: // status
            value = 0x1;
            if (copy_to_user((void __user*)arg, &value, sizeof(uint32_t)))
                ret = -EFAULT;
            printk("virtex_dev_ioctl:%d 0x%08x, offset=0x%x, status=%08lx\n", __LINE__, cmd, virt.offset, value);
            break;
        case 0x10c: // debug
            value = 0xff;
            if (copy_to_user((void __user*)arg, &value, sizeof(uint32_t)))
                ret = -EFAULT;
            printk("virtex_dev_ioctl:%d 0x%08x, offset=0x%x, debug=%08lx\n", __LINE__, cmd, virt.offset, value);
            break;
        default:
            printk("virtex_dev_ioctl:%d 0x%08x, 0x%08x, not deal\n", __LINE__, cmd, virt.offset);
            ret = -EINVAL;
            break;
        }
        mutex_unlock(&g_state_lock);
        break;
    default:
        return -ENOTTY;
    }
    return ret;
}

static const struct file_operations virtex_dev_ops = {
    .owner = THIS_MODULE,
    .read = virtex_dev_read,
    .write = virtex_dev_write,
    .open = virtex_dev_open,
    .release = virtex_dev_close,
    .unlocked_ioctl = virtex_dev_ioctl,
    .poll = virtex_dev_select_poll,
    .mmap = virtex_dev_mmap,
};

// 软中断处理
static void virtex_tasklet_func(unsigned long data)
{
    atomic_set(&ev_ok, 1);
    wake_up_interruptible(&select_waitq);
    printk("virtex_tasklet_func: softirq triggered, ev_ok=%d\n", atomic_read(&ev_ok));
}

// 触发软中断
void virtex_softirq_raise(void)
{
    tasklet_schedule(&virtex_tasklet);
}
EXPORT_SYMBOL(virtex_softirq_raise);

static int __init device_init(void)
{
    int stat;

    if (g_majId < 0 || g_majId > 0xfff || g_minid < 0 || g_minid > 0xfffff) {
        printk("invalid major/minor number\n");
        return -EINVAL;
    }

    msg_init(&g_queue);
    tasklet_init(&virtex_tasklet, virtex_tasklet_func, 0);

    if (g_majId) //传入了主设备号用静态的方法
    {
        printk("devno = %d:%d.\n", g_majId, g_minid);                        //主设备号
        g_devNo = MKDEV(g_majId, g_minid);                                   //主次设备号合成一个dev_t类型
        stat = register_chrdev_region(g_devNo, DEVICE_NUMBER, DEVICE_SNAME); //静态分配
        if (stat < 0) {
            printk("register_chrdev_region error!\n");
            goto err_tasklet;
        }
        printk("register_chrdev_region ok!\n");
    } else //没有传入主设备号用动态的方法
    {
        stat = alloc_chrdev_region(&g_devNo, DEVICE_MINOR_NUMBER, DEVICE_NUMBER, DEVICE_DNAME); //动态分配
        if (stat < 0) {
            printk("alloc_chrdev_region error!\n");
            goto err_tasklet;
        }
        printk("alloc_chrdev_region ok!\n");
        g_majId = MAJOR(g_devNo); //从dev_t中分离出主设备号
        g_minid = MINOR(g_devNo); //从dev_t中分离出次设备号
        printk("majno = %d, minno = %d\n", g_majId, g_minid);
    }

    cdev_init(&g_cdev, &virtex_dev_ops);       //初始化cdev
    g_cdev.owner = THIS_MODULE;
    stat = cdev_add(&g_cdev, g_devNo, DEVICE_NUMBER); //注册到内核
    if (stat < 0) {
        printk("cdev_add error!\n");
        goto err_region;
    }

    //注册类
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 0, 0)
    g_class = class_create(DEVICE_CLASS_NAME);
#else
    g_class = class_create(THIS_MODULE, DEVICE_CLASS_NAME);
#endif
    if (IS_ERR(g_class)) {
        stat = PTR_ERR(g_class);
        goto err_cdev;
    }
    g_device = device_create(g_class, NULL, g_devNo, NULL, DEVICE_NODE_NAME); //注册设备
    if (IS_ERR(g_device)) {
        stat = PTR_ERR(g_device);
        goto err_class;
    }

    printk("virtex tasklet init ok, ddrOk=%d\n", atomic_read(&g_ddrOk));
    return 0;

err_class:
    class_destroy(g_class);
err_cdev:
    cdev_del(&g_cdev);
err_region:
    unregister_chrdev_region(g_devNo, DEVICE_NUMBER);
err_tasklet:
    tasklet_kill(&virtex_tasklet);
    msg_deinit(&g_queue);
    return stat;
}

static void __exit device_exit(void)
{
    tasklet_kill(&virtex_tasklet);
    cdev_del(&g_cdev);                                                //注销cdev
    device_destroy(g_class, g_devNo);                                 //注销设备
    class_destroy(g_class);                                           //注销类
    unregister_chrdev_region(g_devNo, DEVICE_NUMBER);
    {
        unsigned long flags;
        spin_lock_irqsave(&g_queue_lock, flags);
        msg_deinit(&g_queue);
        spin_unlock_irqrestore(&g_queue_lock, flags);
    }
    printk("virtex device exit ok!\n");
}

module_init(device_init); // late_initcall
module_exit(device_exit);

MODULE_LICENSE("GPL");
