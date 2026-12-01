#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

#include "console/console.h"
#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "smp_dfu.h"
#include "esp_http.h" /* http_get_pkg_size()：升级包字节数（HTTP 下载成功后记录） */

#include "esp_central.h"

#include "nvs_flash.h"
/* BLE 相关头文件 */
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"

static bool conn_flag = false;
struct peer * peer_handle = NULL;
static const char * tag = "NimBLE_BLE_CENT";
#define BLE_MAX_CONNECTIONS 1

#define SMP_DFU_IMAGE_LEN (500 * 1024)

/** SMP service UUID value：128 位 UUID 要按"小端"逐字节写满 16 个 */
#define SMP_BT_SVC_UUID_VAL                                                                                                                \
    BLE_UUID128_DECLARE(0x84, 0xaa, 0x60, 0x74, 0x52, 0x8a, 0x8b, 0x86, 0xd3, 0x4c, 0xb7, 0x1d, 0x1d, 0xdc, 0x53, 0x8d)

/** SMP characteristic UUID value */
#define SMP_BT_CHR_UUID_VAL                                                                                                                \
    BLE_UUID128_DECLARE(0x48, 0x7c, 0x99, 0x74, 0x11, 0x26, 0x9e, 0xae, 0x01, 0x4e, 0xce, 0xfb, 0x28, 0x78, 0x2e, 0xda)

/*** 包含可订阅特征的服务 UUID ***/
static const ble_uuid_t * remote_svc_uuid = SMP_BT_SVC_UUID_VAL;

/*** 可订阅特征的 UUID ***/
static const ble_uuid_t * remote_chr_uuid = SMP_BT_CHR_UUID_VAL;

static void blecent_scan(void);
int blecent_gap_event(struct ble_gap_event * event, void * arg);

/* IDF 6.x 的 store/config/ble_store_config.h 已不再声明这个函数（虽然 .c 里还有实现），
 * 官方示例 blecent / bleprph 也是在本文件里自己声明一次。少了它就会报
 * implicit declaration of function 'ble_store_config_init'。 */
void ble_store_config_init(void);

void blecent_on_reset(int reason)
{
    MODLOG_DFLT(ERROR, "Resetting state; reason=%d\n", reason);
}

void blecent_on_sync(void)
{
    int rc;

    /* 确保已设置正确的身份地址（优先 public） */
    rc = ble_hs_util_ensure_addr(0);
    assert(rc == 0);

    /* 开始扫描要连接的 Peripheral */
    blecent_scan();
}

/**
 * 对端服务发现完成后调用。
 */
static void blecent_on_disc_complete(const struct peer * peer, int status, void * arg)
{

    if (status != 0)
    {
        /* 服务发现失败，断开连接 */
        MODLOG_DFLT(
            ERROR,
            "Error: Service discovery failed; status=%d "
            "conn_handle=%d\n",
            status, peer->conn_handle
        );
        ble_gap_terminate(peer->conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }

    /* 服务发现成功，此时已拿到对端支持的服务、特征和描述符完整列表 */
    MODLOG_DFLT(
        INFO,
        "Service discovery complete; status=%d "
        "conn_handle=%d\n",
        status, peer->conn_handle
    );

    /* 对对端执行三步 GATT 流程：读、写、订阅 ANS 的通知 */
}

/**
 * 判断是否应尝试连接该广播的发送方。
 * 广播为可连接、且广播数据里带目标 128 位服务 UUID 时返回 1。
 * 注意：uuid 列表为空时 fields.uuids128 是 NULL，必须先看 num_uuids128。
 */
static int blecent_should_connect(const struct ble_gap_disc_desc * disc)
{
    struct ble_hs_adv_fields fields;
    int rc;

    /* 设备必须广播为可连接 */
    if (disc->event_type != BLE_HCI_ADV_RPT_EVTYPE_ADV_IND && disc->event_type != BLE_HCI_ADV_RPT_EVTYPE_DIR_IND)
    {
        return 0;
    }

    rc = ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data);
    if (rc != 0)
    {
        return 0;
    }

    /* 广播里没有 128 位 UUID 时 fields.uuids128 是 NULL，
     * 不能直接解引用；num_uuids128 为 0 时循环本来也不会进来。 */
    for (int i = 0; i < fields.num_uuids128; i++)
    {
        if (ble_uuid_cmp(&fields.uuids128[i].u, remote_svc_uuid) == 0)
        {
            return 1;
        }
    }

    return 0;
}

/**
 * 该广播“值得连接”时，连接其发送方。
 * 判断标准：广播为可连接，且广播里带目标 128 位服务 UUID。
 */
static void blecent_connect_if_interesting(void * disc)
{
    uint8_t own_addr_type;
    int rc;
    ble_addr_t * addr;

    /* 不关心的广播方直接忽略 */
    if (!blecent_should_connect((struct ble_gap_disc_desc *)disc))
    {
        return;
    }

    /* 发起连接前必须先停止扫描 */
    rc = ble_gap_disc_cancel();
    if (rc != 0)
    {
        MODLOG_DFLT(DEBUG, "Failed to cancel scan; rc=%d\n", rc);
        return;
    }

    /* 确定连接时使用的地址类型（暂不使用隐私地址） */
    rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0)
    {
        MODLOG_DFLT(ERROR, "error determining address type; rc=%d\n", rc);
        return;
    }

    /* 尝试连接广播方，超时 30 秒（30000 ms） */
    addr = &((struct ble_gap_disc_desc *)disc)->addr;

    rc = ble_gap_connect(own_addr_type, addr, 30000, NULL, blecent_gap_event, NULL);
    if (rc != 0)
    {
        MODLOG_DFLT(
            ERROR,
            "Error: Failed to connect to device; addr_type=%d "
            "addr=%s; rc=%d\n",
            addr->type, addr_str(addr->val), rc
        );
        return;
    }
}

int blecent_gap_event(struct ble_gap_event * event, void * arg)
{
    struct ble_gap_conn_desc desc;
    struct ble_hs_adv_fields fields;
    int rc;

    switch (event->type)
    {
        case BLE_GAP_EVENT_DISC:
        { //检测到新的广播报告
            char mac[18];

            /* 空口地址是小端存储，倒过来打印才是人看的顺序 */
            snprintf(
                mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", event->disc.addr.val[5], event->disc.addr.val[4],
                event->disc.addr.val[3], event->disc.addr.val[2], event->disc.addr.val[1], event->disc.addr.val[0]
            );

            rc = ble_hs_adv_parse_fields(&fields, event->disc.data,
                                         event->disc.length_data); //获取广播报告到fields
            if (rc != 0)
            {
                /* 解析失败以前是静默 return，先把这种情况暴露出来 */
                ESP_LOGW(tag, "adv parse fail rc=%d mac=%s event_type=%d len=%d", rc, mac, event->disc.event_type, event->disc.length_data);
                return 0;
            }

            /* GAP 发现过程中收到一条广播报告 打印*/
            print_adv_fields(&fields);

            /* 若该广播方值得连接，则尝试连接 */
            blecent_connect_if_interesting(&event->disc);
            return 0;
        }

        case BLE_GAP_EVENT_CONNECT:
            /* 新连接建立，或连接尝试失败 */
            if (event->connect.status == 0)
            {
                /* 连接建立成功 */
                MODLOG_DFLT(INFO, "Connection established ");

                ble_gattc_exchange_mtu(event->connect.conn_handle, NULL, NULL);

                rc = ble_gap_conn_find(event->connect.conn_handle, &desc);
                assert(rc == 0);
                print_conn_desc(&desc);
                MODLOG_DFLT(INFO, "\n");

                /* 记录对端 */
                rc = peer_add(event->connect.conn_handle);
                if (rc != 0)
                {
                    MODLOG_DFLT(ERROR, "Failed to add peer; rc=%d\n", rc);
                    return 0;
                }
                /* 记录最近一次连接，按键 2 要用 */
                peer_handle = peer_find(event->connect.conn_handle);

                /* 执行服务发现 */
                rc = peer_disc_all(event->connect.conn_handle, blecent_on_disc_complete, NULL);
                if (rc != 0)
                {
                    MODLOG_DFLT(ERROR, "Failed to discover services; rc=%d\n", rc);
                    return 0;
                }
                conn_flag = true;
            }
            else
            {
                /* 连接失败，恢复扫描 */
                MODLOG_DFLT(ERROR, "Error: Connection failed; status=%d\n", event->connect.status);
                blecent_scan();
                conn_flag = false;
            }

            return 0;

        case BLE_GAP_EVENT_DISCONNECT:
            /* 连接已断开 */
            MODLOG_DFLT(INFO, "disconnect; reason=%d ", event->disconnect.reason);
            print_conn_desc(&event->disconnect.conn);
            MODLOG_DFLT(INFO, "\n");

            /* 删除对端记录 */
            peer_delete(event->disconnect.conn.conn_handle);
            peer_handle = NULL;

            /* 恢复扫描 */
            blecent_scan();
            conn_flag = false;
            return 0;

        case BLE_GAP_EVENT_DISC_COMPLETE:
            MODLOG_DFLT(INFO, "discovery complete; reason=%d\n", event->disc_complete.reason);
            return 0;

        case BLE_GAP_EVENT_ENC_CHANGE:
            /* 该连接的加密状态发生变化 */
            MODLOG_DFLT(INFO, "encryption change event; status=%d ", event->enc_change.status);
            rc = ble_gap_conn_find(event->enc_change.conn_handle, &desc);
            assert(rc == 0);
            print_conn_desc(&desc);
            return 0;

        case BLE_GAP_EVENT_CACHE_ASSOC:
            return 0;

        case BLE_GAP_EVENT_NOTIFY_RX:
        {
            /* 收到对端发来的通知或指示 */
            uint16_t nlen = OS_MBUF_PKTLEN(event->notify_rx.om);
            static uint8_t nbuf[512];

            if (nlen > sizeof(nbuf))
            {
                nlen = sizeof(nbuf);
            }
            os_mbuf_copydata(event->notify_rx.om, 0, nlen, nbuf);

            //解析收到的数据
            msp_dfu_get_notify(nbuf, nlen);

            MODLOG_DFLT(
                INFO,
                "received %s; conn_handle=%d attr_handle=%d "
                "attr_len=%d\n",
                event->notify_rx.indication ? "indication" : "notification", event->notify_rx.conn_handle, event->notify_rx.attr_handle,
                nlen
            );
            return 0;
        }

        case BLE_GAP_EVENT_MTU:
            MODLOG_DFLT(
                INFO, "mtu update event; conn_handle=%d cid=%d mtu=%d\n", event->mtu.conn_handle, event->mtu.channel_id, event->mtu.value
            );
            return 0;

        case BLE_GAP_EVENT_REPEAT_PAIRING:
            /* 删除旧绑定 */
            rc = ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc);
            assert(rc == 0);
            ble_store_util_delete_peer(&desc.peer_id_addr);

            /* 返回 BLE_GAP_REPEAT_PAIRING_RETRY，让主机继续配对流程 */
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        default:
            return 0;
    }
}

static void blecent_scan(void)
{
    uint8_t own_addr_type; //本机地址类型
    struct ble_gap_disc_params disc_params = {0};
    int rc;

    /* 确定扫描时使用的地址类型（暂不使用隐私地址） */
    rc = ble_hs_id_infer_auto(0, &own_addr_type); //获取本机地址类型
    if (rc != 0)
    {
        MODLOG_DFLT(ERROR, "error determining address type; rc=%d\n", rc);
        return;
    }

    // 让控制器过滤重复广播，避免反复处理同一设备的广播。
    disc_params.filter_duplicates = 1;

    //被动扫描
    disc_params.passive = 1;

    /* 其余参数用默认值 */
    disc_params.itvl = 0;
    disc_params.window = 0;
    disc_params.filter_policy = 0;
    disc_params.limited = 0;

    //启动 BLE 扫描流程
    rc = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &disc_params, blecent_gap_event, NULL);
    if (rc != 0)
    {
        MODLOG_DFLT(ERROR, "Error initiating GAP discovery procedure; rc=%d\n", rc);
    }
}

void ble_stop(void)
{
    //终止扫描
    ble_gap_disc_cancel();

    if (conn_flag == true)
    {
        //断开连接,原因：本地主动断开
        ble_gap_terminate(peer_handle->conn_handle, BLE_ERR_CONN_TERM_LOCAL);
    }

    nimble_port_stop();   //停止协议
    nimble_port_deinit(); //反初始化
}

void blecent_host_task(void * arg)
{
    ESP_LOGI(tag, "BLE Host Task Started");

    nimble_port_run(); //开启协议栈

    nimble_port_freertos_deinit(); //删除freertos任务
}

void ble_init(void)
{
    esp_err_t ret = nvs_flash_init(); //初始化FLASH
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    esp_log_level_set("NimBLE", ESP_LOG_NONE);

    ret = nimble_port_init(); //初始化协议栈
    if (ret != ESP_OK)
    {
        ESP_LOGE(tag, "Failed to init nimble %d ", ret);
        return;
    }

    /* 配置主机 */
    ble_hs_cfg.reset_cb = blecent_on_reset;                //协议栈复位
    ble_hs_cfg.sync_cb = blecent_on_sync;                  //协议栈同步（controller层和core层的同步）
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr; //存储状态

    int rc;
    rc = peer_init(MYNEWT_VAL(BLE_MAX_CONNECTIONS), 64, 64, 64); //初始化配对内存池（malloc）
    assert(rc == 0);

    int m;

    m = ble_svc_gap_device_name_set("nimble-blecent"); //设置设备名称
    assert(m == 0);

    ble_store_config_init(); //配置主机，设置处理安全材料读取、写入和删除的存储回调。

    nimble_port_freertos_init(blecent_host_task); ///创建一个运行 nimble 的freertos任务。它会借助 esp_nimble_enable() 启用 nimble 协议栈。

}
