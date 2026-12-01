#include "smp_dfu.h"
#include <string.h>

#include "esp_log.h"
#include "esp_partition.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "host/ble_att.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"

#include "zcbor_bulk.h"
#include "zcbor_encode.h"
#include <zcbor_common.h>
#include <zcbor_decode.h>

#include "esp_central.h" /* struct peer / peer_chr_find_uuid / peer_find */

#define UPDATA_BUF_SIZE 200
#define RSP_TIMEOUT_MS  3000

#define SMP_DFU_LOG_LEVEL ESP_LOG_INFO

static const esp_partition_t * s_part; //flash分片开始
uint8_t falsh_buf[UPDATA_BUF_SIZE];
static bt_dfu_smp_rsp_state_t smp_data;
static const struct peer * peer_handle; //连接句柄

static uint8_t s_wait_group;
static uint8_t s_wait_id;
static uint8_t s_wait_seq;

bool dfu_finsh = false;
bool confirm = true;

/* ---------- 应答解析出来的内容 ---------- */
static uint32_t s_rsp_rc;        /* 0 = 成功，其他值见 mcumgr 错误码 */
static uint32_t s_rsp_off;       /* 上传应答里的"下一片偏移" */
static uint32_t s_max_payload;   /* mcumgr params 应答：对端能收的最大载荷 */
static uint8_t s_image_hash[32]; /* 镜像列表里 slot 1 的 hash */
static size_t s_image_hash_len;

StaticSemaphore_t xSemaphoreBuffer;
SemaphoreHandle_t xSemaphore = NULL;

TaskHandle_t smp_task_handle; //smp任务句柄

static const char * smp = "SMP_C";

//获取信号量，只有对端发来通知，并且解完码才释放信号量
static bool wait_rsp(void)
{
    return xSemaphoreTake(xSemaphore, pdMS_TO_TICKS(RSP_TIMEOUT_MS)) == pdTRUE;
}

/* 每片取多少字节：本地 falsh_buf 的 125 是上限，对端说自己更小就听对端的 */
static size_t smp_chunk_size(void)
{
    size_t n = UPDATA_BUF_SIZE;

    if (s_max_payload != 0 && s_max_payload < n)
    {
        n = s_max_payload;
    }
    return n;
}

static int flash_init(void)
{
    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "storage");
    if (s_part == NULL)
    {
        ESP_LOGE(smp, "找不到 storage 分区");
        return -1;
    }

    ESP_LOGI(smp, "storage 分区：偏移 0x%X，容量 %u KB", (unsigned)s_part->address, (unsigned)(s_part->size / 1024));
    return 0;
}

static void flash_read(bt_dfu_smp_rsp_state_t * p_state)
{
    size_t remain = (p_state->offset < p_state->total_size) ? (p_state->total_size - p_state->offset) : 0;

    /* 每片多大：本地缓冲上限 125，对端上限更小就用对端的（见 smp_chunk_size）*/
    size_t max_payload = smp_chunk_size();

    size_t n = (remain < max_payload) ? remain : max_payload;

    p_state->chunk_size = n;
    p_state->data = falsh_buf;

    if (n > 0)
    {
        ESP_ERROR_CHECK(esp_partition_read(s_part, p_state->offset, falsh_buf, n));
    }

    ESP_LOGD(smp, "读 flash：offset=%u，len=%u", (unsigned)p_state->offset, (unsigned)n);
}

int ble_gatt_attr_cb(uint16_t conn_handle, const struct ble_gatt_error * error, struct ble_gatt_attr * attr, void * arg)
{
    ESP_LOGI(smp, "CCCD 写入结果 status=%d", error->status);
    return 0;
}

static void enable_ser_cccd(const struct peer * peer)
{
    const struct peer_dsc * cccd_dsc;
    uint8_t value[2];

    //找到cccd描述符
    cccd_dsc = peer_dsc_find_uuid(peer, SMP_BT_SVC_UUID_VAL, SMP_BT_CHR_UUID_VAL, BLE_UUID16_DECLARE(BLE_GATT_DSC_CLT_CFG_UUID16));
    if (cccd_dsc == NULL)
    {
        ESP_LOGE(smp, "SMP 特征没有 CCCD 描述符");
        return;
    }

    value[0] = 1;
    value[1] = 0;

    ESP_LOGI(smp, "订阅 SMP 通知：写 CCCD（handle=0x%04X）", cccd_dsc->dsc.handle);

    //向cccd写1，使能cccd通知
    ble_gattc_write_flat(peer->conn_handle, cccd_dsc->dsc.handle, value, sizeof(value), ble_gatt_attr_cb, NULL);
}

/* 比较 CBOR 文本串和 C 字符串（CBOR 的 tstr 不带 '\0'，不能直接 strcmp） */
static bool key_is(const struct zcbor_string * k, const char * name)
{
    size_t n = strlen(name);
    return (k->len == n) && (memcmp(k->value, name, n) == 0);
}

static bool decode_key(zcbor_state_t * dec, struct zcbor_string * str, uint32_t * num, bool * is_str)
{
    if (dec->payload >= dec->payload_end)
    {
        return false;
    }

    if ((*dec->payload >> 5) == 3)
    { /* major type 3 = 文本串 */
        *is_str = true;
        return zcbor_tstr_decode(dec, str);
    }

    *is_str = false;
    return zcbor_uint32_decode(dec, num);
}

static bool parse_image_list(zcbor_state_t * dec)
{
    bool ok = zcbor_list_start_decode(dec);

    while (ok && !zcbor_array_at_end(dec))
    {
        uint8_t hash[32];
        size_t hash_len = 0;
        uint32_t slot = 0xFFFFFFFF;
        bool slot_ok = false;

        ok = zcbor_map_start_decode(dec);
        while (ok && !zcbor_array_at_end(dec))
        {
            struct zcbor_string key;
            uint32_t key_num = 0;
            bool is_str;

            ok = decode_key(dec, &key, &key_num, &is_str);
            if (!ok)
                break;

            /* 标准 mcumgr 用文本 key（"image"/"slot"/"hash"），老格式是整数 0/3 */
            if ((is_str && (key_is(&key, "image") || key_is(&key, "slot"))) || (!is_str && key_num == 0))
            {
                ok = zcbor_uint32_decode(dec, &slot);
                slot_ok = ok;
            }
            else if ((is_str && key_is(&key, "hash")) || (!is_str && key_num == 3))
            {
                struct zcbor_string h;
                ok = zcbor_bstr_decode(dec, &h);
                if (ok && h.len <= sizeof(hash))
                {
                    memcpy(hash, h.value, h.len);
                    hash_len = h.len;
                }
            }
            else
            {
                ok = zcbor_any_skip(dec, NULL);
            }
        }
        ok = ok && zcbor_map_end_decode(dec);

        if (ok && hash_len > 0)
        {
            if ((slot_ok && slot == 1) || s_image_hash_len == 0)
            {
                memcpy(s_image_hash, hash, hash_len);
                s_image_hash_len = hash_len;
            }
        }
    }

    return ok && zcbor_list_end_decode(dec);
}

static bool decode_images(zcbor_state_t * dec, void * arg)
{
    (void)arg;
    return parse_image_list(dec);
}

/* 收到从机的应答：解析包头 + CBOR 体，存结果，放开信号量 */
void msp_dfu_get_notify(uint8_t * buf, uint16_t len)
{
    int err = 0;
    bt_dfu_smp_header_t head;
    uint16_t size;
    int32_t rc = 0; /* 应答里没有 rc 字段时按成功算（读应答就是这样） */
    uint32_t off = 0;
    size_t decoded = 0;
    uint32_t buf_count;
    bool ok;

    if (buf == NULL || len < 8)
    {
        return;
    }

    /* 1. 包头：第 0~7 字节，长度和组号都是大端 */
    head.op = buf[0];
    head.flags = buf[1];
    head.len_h8 = buf[2];
    head.len_l8 = buf[3];
    head.group_h8 = buf[4];
    head.group_l8 = buf[5];
    head.seq = buf[6];
    head.id = buf[7];

    size = (head.len_h8 << 8) + (head.len_l8);

    /* CBOR 体在前 8 字节 SMP 头之后 */
    if ((size_t)size + 8 > len)
    {
        size = (uint16_t)(len - 8);
    }

    ZCBOR_STATE_D(dec, 3, buf + 8, size, 1, 0);

    ESP_LOGD(smp, "RX op=%u group=%u id=%u seq=%u len=%u", head.op, head.group_l8, head.id, head.seq, size);

    /* 2. 只处理"应答"，而且必须是我正在等的那一条 */
    if (head.op != OP_READ_RESPONDSE && head.op != OP_WRITE_RESPONDSE)
    {
        ESP_LOGD(smp, "不是应答（op=%u），忽略", head.op);
        return;
    }

    if (head.group_l8 != s_wait_group || head.id != s_wait_id || head.seq != s_wait_seq)
    {
        ESP_LOGD(
            smp, "不匹配：收到 g=%u id=%u seq=%u，在等 g=%u id=%u seq=%u，丢弃", head.group_l8, head.id, head.seq, s_wait_group, s_wait_id,
            s_wait_seq
        );
        return; /* 迟到的、别的命令的应答，直接丢 */
    }

    if (head.group_l8 == GROUP_IMAGE && head.id == ID_IMG_UPLOAD)
    {
        struct zcbor_map_decode_key_val img_upload_decode[] = {
            ZCBOR_MAP_DECODE_KEY_DECODER("rc", zcbor_int32_decode, &rc),
            ZCBOR_MAP_DECODE_KEY_DECODER("off", zcbor_uint32_decode, &off),
        };

        err = zcbor_map_decode_bulk(dec, img_upload_decode, ARRAY_SIZE(img_upload_decode), &decoded);
    }
    else if (head.group_l8 == GROUP_IMAGE && head.id == ID_IMG_STATE && head.op == OP_READ_RESPONDSE)
    {
        struct zcbor_map_decode_key_val image_list_decode[] = {
            ZCBOR_MAP_DECODE_KEY_DECODER("rc", zcbor_int32_decode, &rc),
            ZCBOR_MAP_DECODE_KEY_DECODER("images", decode_images, NULL),
        };

        err = zcbor_map_decode_bulk(dec, image_list_decode, ARRAY_SIZE(image_list_decode), &decoded);
    }
    else if (head.group_l8 == GROUP_OS && head.id == ID_OS_PARAMS)
    {
        struct zcbor_map_decode_key_val ack_len_decode[] = {
            ZCBOR_MAP_DECODE_KEY_DECODER("buf_size", zcbor_uint32_decode, &s_max_payload),
            ZCBOR_MAP_DECODE_KEY_DECODER("buf_count", zcbor_uint32_decode, &buf_count),
        };

        err = zcbor_map_decode_bulk(dec, ack_len_decode, ARRAY_SIZE(ack_len_decode), &decoded);
    }
    else if (head.group_l8 == GROUP_OS && head.id == ID_OS_RESET)
    {
        dfu_finsh = true;
        ESP_LOGI(smp, "收到重置应答");
    }
    else
    {
        ok = zcbor_any_skip(dec, NULL);
        if (ok == true)
        {
            err = 0;
        }
    }

    if (err != 0)
    {
        ESP_LOGW(smp, "应答解析失败（group=%u id=%u）", head.group_l8, head.id);
    }

    ESP_LOGD(smp, "应答解析：rc=%d off=%u", (int)rc, (unsigned)off);

    if (err == 0 && head.group_l8 == GROUP_OS && head.id == ID_OS_PARAMS)
    {
        ESP_LOGI(smp, "对端 mcumgr 最大载荷 %u 字节", (unsigned)s_max_payload);
    }

    /* 镜像列表只在 SMP_IMAGE_STATE 的读应答里出现，解析到了就打一行 */
    if (err == 0 && head.group_l8 == GROUP_IMAGE && head.id == ID_IMG_STATE && head.op == OP_READ_RESPONDSE && s_image_hash_len > 0)
    {
        ESP_LOGI(
            smp, "镜像 hash（%u 字节）：%02X%02X…%02X", (unsigned)s_image_hash_len, s_image_hash[0], s_image_hash[1],
            s_image_hash[s_image_hash_len - 1]
        );
    }

    /* 4. 存结果 */
    s_rsp_rc = (uint32_t)rc;
    s_rsp_off = off;

    if (rc != 0)
    {
        ESP_LOGE(smp, "对端返回 rc=%u（group=%u id=%u）对端解析数据包失败", (unsigned)rc, head.group_l8, head.id);

        ble_gap_terminate(peer_handle->conn_handle, BLE_ERR_CONN_TERM_LOCAL);
    }

    /* 上传应答里的 off 是"下一片该从哪开始"，用它校准本地偏移；
     * 只接受往前的，防止对端返回 0 时把进度打回去 */
    if (head.group_l8 == GROUP_IMAGE && head.id == ID_IMG_UPLOAD && rc == 0)
    {
        if (s_rsp_off > smp_data.offset)
        {
            smp_data.offset = s_rsp_off;
        }
        else if (s_rsp_off != smp_data.offset)
        {
            ESP_LOGW(smp, "偏移不一致：对端 %u，本地 %u", (unsigned)s_rsp_off, (unsigned)smp_data.offset);
        }
    }

    if (xSemaphore != NULL && err == 0) //释放信号量
    {
        xSemaphoreGive(xSemaphore);
    }
}

/**
 * @brief 构建SMP包头
 *
 * @return bt_dfu_smp_header_t
 */
static bt_dfu_smp_header_t smp_head_com(uint8_t op, uint16_t len, uint16_t group, uint8_t seq, uint8_t id)
{
    bt_dfu_smp_header_t head;

    memset(&head, 0, sizeof(head));

    head.op = op;
    head.flags = 0;
    head.len_h8 = (uint8_t)((len >> 8) & 0xFF);
    head.len_l8 = (uint8_t)((len >> 0) & 0xFF);
    head.group_h8 = (uint8_t)((group >> 8) & 0xFF);
    head.group_l8 = (uint8_t)((group >> 0) & 0xFF);
    head.seq = seq;
    head.id = id;

    return head;
}

/**
 * @brief 从flash中读数据，并编码数据，更新数据偏移和数据包号
 *
 * @param p_data 源数据
 * @param p_smp_data 数据参数
 * @return smp_tr_data_t
 */
static smp_tr_data_t image_upload(smp_data_t * p_data, bt_dfu_smp_rsp_state_t * p_smp_data)
{
    smp_tr_data_t smp_tr_data = {0};
    size_t payload_len;
    uint32_t off = (uint32_t)p_smp_data->offset;
    zcbor_state_t zse[3];
    bool ok = true;

    memset(p_data, 0, sizeof(*p_data));

    //从flash中读
    flash_read(p_smp_data);

    //新建编码状态（3 个 state = 1 份备份）,编码数据存到p_data->payload中
    zcbor_new_encode_state(zse, ARRAY_SIZE(zse), p_data->payload, sizeof(p_data->payload), 0);

    ok = ok && zcbor_map_start_encode(zse, 4);
    /* "data": 当前包携带的固件数据 */
    ok = ok && zcbor_tstr_put_lit(zse, "data");
    ok = ok && zcbor_bstr_encode_ptr(zse, (const char *)p_smp_data->data, p_smp_data->chunk_size);

    /* "len": 整个固件文件的总长度 */
    ok = ok && zcbor_tstr_put_lit(zse, "len");
    ok = ok && zcbor_uint32_put(zse, (uint32_t)p_smp_data->total_size);

    /* "off": 当前数据在固件文件中的偏移 */
    ok = ok && zcbor_tstr_put_lit(zse, "off");
    ok = ok && zcbor_uint32_put(zse, off);

    ok = ok && zcbor_map_end_encode(zse, 4);
    if (!ok || zcbor_peek_error(zse) != 0)
    {
        ESP_LOGE(smp, "CBOR 编码失败: %d", (int)zcbor_peek_error(zse));
        return smp_tr_data;
    }

    //获取长度
    payload_len = 1 + (size_t)(zse->payload - (p_data->payload + 1));

    //定义smp帧头（len 字段只算 CBOR 体，不含 8 字节头）
    p_data->head = smp_head_com(OP_WRITE_REQUEST, payload_len, GROUP_IMAGE, p_smp_data->now_num - 1, ID_IMG_UPLOAD);

    /* 发完这一片再推进偏移 */
    p_smp_data->offset += p_smp_data->chunk_size; //大小偏移
    p_smp_data->now_num++;                        //包号

    smp_tr_data.data = p_data;                      //获取数据
    smp_tr_data.payload_len = (uint8_t)payload_len; //记录长度

    return smp_tr_data;
}

/* 发送一帧数据 */
static int smp_send(const smp_data_t * p_data, uint16_t len)
{
    const struct peer_chr * chr;
    int rc;

    chr = peer_chr_find_uuid(peer_handle, SMP_BT_SVC_UUID_VAL, SMP_BT_CHR_UUID_VAL);
    if (chr == NULL)
    {
        ESP_LOGE(smp, "对端没有 SMP 特征");
        return -1;
    }

    //获取当前包命令，以应对回应包
    s_wait_group = p_data->head.group_l8;
    s_wait_id = p_data->head.id;
    s_wait_seq = p_data->head.seq;

    ESP_LOGD(smp, "TX op=%u group=%u id=%u seq=%u len=%u", p_data->head.op, p_data->head.group_l8, p_data->head.id, p_data->head.seq, len);

    rc = ble_gattc_write_no_rsp_flat(peer_handle->conn_handle, chr->chr.val_handle, p_data, len);
    if (rc != 0)
    {
        ESP_LOGE(smp, "写特征失败 rc=%d（seq=%u）", rc, p_data->head.seq);
    }
    return rc;
}

void smp_get_dfu_size(uint32_t len)
{
    if (len)
    {
        smp_data.total_size = len;
    }
}

/**
 * @brief 发送命令
 *
 * @param p_smp_data 要发送的数据（未经处理）
 * @param peer 对端信息
 * @param state 命令状态
 */
static void smp_dfu_send_commend(smp_tr_data_t * p_smp_data, const struct peer * peer, dfu_state_t state)
{
    size_t size;               //此条数据包大小
    uint16_t mtu;              //蓝牙MTU大小
    zcbor_state_t zse[2];      //编码结构体
    static smp_data_t s_frame; //

    memset(p_smp_data, 0, sizeof(smp_tr_data_t));
    memset(&s_frame, 0, sizeof(s_frame));
    memset(zse, 0, sizeof(zse));

    p_smp_data->data = &s_frame;
    p_smp_data->payload_len = 0;

    //初始化编码状态（SMP_TEST 用这一份）
    zcbor_new_encode_state(zse, ARRAY_SIZE(zse), s_frame.payload, sizeof(s_frame.payload), 0);
    //确定mtu大小
    mtu = ble_att_mtu(peer->conn_handle);

    switch (state)
    {
        case SMP_ACK_LEN:
        {
            ESP_LOGI(smp, "读 mcumgr 参数（group 0 / id 6）");
            p_smp_data->data->payload[0] = 0xA0;
            size = sizeof(bt_dfu_smp_header_t) + 1;

            bt_dfu_smp_header_t head = smp_head_com(OP_READ_REQUEST, 1, GROUP_OS, 1, ID_OS_PARAMS); //编写Smp头命令
            p_smp_data->data->head = head;

            smp_send(p_smp_data->data, size);
        }
        break;

        case SMP_IMAGE_UPLOADEM:
        {
            if (wait_rsp()) //获取信号量，等待信号量被释放，也就是收到了上一包的从机的回复 1
            {
                *p_smp_data = image_upload(&s_frame, &smp_data);
                if (p_smp_data->data == NULL)
                {
                    break;
                }
                size = sizeof(s_frame.head) + p_smp_data->payload_len;

                if (mtu < size)
                {
                    ESP_LOGW(smp, "MTU %u 放不下 %u 字节", mtu, (unsigned)size);
                    break;
                }

                smp_send(p_smp_data->data, size);
            }
        }
        break;

        case SMP_IMAGE_STATE:
        {
            ESP_LOGI(smp, "读镜像列表（group 1 / id 0）");
            if (wait_rsp())
            {
                p_smp_data->data->payload[0] = 0xA0;
                size = sizeof(bt_dfu_smp_header_t) + 1;

                p_smp_data->data->head = smp_head_com(OP_READ_REQUEST, 1, GROUP_IMAGE, 1, ID_IMG_STATE);

                smp_send(p_smp_data->data, size);
            }
        }
        break;

        case SMP_TEST:
        {
            ESP_LOGI(smp, "标记测试镜像（写 hash + confirm=true）");
            if (wait_rsp())
            {
                //编码此命令数据,此数据在初始化编码状态时，给指向了p_smp_data->data.payload
                zcbor_map_start_encode(zse, 2);
                zcbor_tstr_put_lit(zse, "confirm");
                zcbor_bool_put(zse, confirm);

                zcbor_tstr_put_lit(zse, "hash");
                zcbor_bstr_encode_ptr(zse, (const char *)s_image_hash, ARRAY_SIZE(s_image_hash));

                zcbor_map_end_encode(zse, 2);

                size_t body_len = 1 + (size_t)(zse->payload - (p_smp_data->data->payload + 1));

                //组件smp帧头：test 是"写"，len 只算 CBOR 体
                p_smp_data->data->head = smp_head_com(OP_WRITE_REQUEST, (uint16_t)body_len, GROUP_IMAGE, 1, ID_IMG_STATE);

                smp_send(p_smp_data->data, (uint16_t)(sizeof(bt_dfu_smp_header_t) + body_len));
            }
        }
        break;

        case SMP_RES:
        {
            ESP_LOGI(smp, "请求重启（group 0 / id 5）");
            if (wait_rsp())
            {
                p_smp_data->data->payload[0] = 0xA0;
                size = sizeof(bt_dfu_smp_header_t) + 1;
                //组件smp帧头
                p_smp_data->data->head = smp_head_com(OP_READ_REQUEST, 1, GROUP_OS, 1, ID_OS_RESET);
                smp_send(p_smp_data->data, size);
            }
        }
        break;

        default:
            break;
    }
}

/**
 * @brief 开始发送命令
 *
 * @param peer 对端设备数据
 */
static void start_dfu(const struct peer * peer)
{
    smp_tr_data_t smp_tr;
    size_t sent = 0;

    peer_handle = peer;

    xSemaphore = xSemaphoreCreateBinaryStatic(&xSemaphoreBuffer); //创建二值信号量
    xSemaphoreGive(xSemaphore);                                   //释放信号量 0

    if (flash_init() != 0)
    {
        ESP_LOGE(smp, "flash初始化失败");
    }

    //初始化传输的数据结构
    smp_data.offset = 0;
    smp_data.now_num = 0;
    smp_data.chunk_size = UPDATA_BUF_SIZE;

    ESP_LOGI(smp, "开始 SMP 升级：总长 %u 字节，MTU=%u", (unsigned)smp_data.total_size, ble_att_mtu(peer->conn_handle));

    enable_ser_cccd(peer);

    if (dfu_finsh == true)
    {
        //成功传输固件后启用
        smp_dfu_send_commend(&smp_tr, peer, SMP_TEST);
        ESP_LOGI(smp, "设置标志位");
        dfu_finsh = false;
    }
    else if (dfu_finsh == false)
    {
        //发送一包数据前获取信号量，在收到回复包后释放信号量
        if (wait_rsp())
        {
            smp_dfu_send_commend(&smp_tr, peer, SMP_ACK_LEN);
        }

        ESP_LOGI(smp, "每片 %u 字节，开始上传", (unsigned)smp_chunk_size());

        //分片发送数据，每发完一片，自增
        while (smp_data.offset < smp_data.total_size)
        {
            size_t before = smp_data.offset;

            smp_dfu_send_commend(&smp_tr, peer, SMP_IMAGE_UPLOADEM);

            if (smp_data.offset == before)
            {
                ESP_LOGE(smp, "第 %u 片没有推进（停在 %u 字节），中止上传", (unsigned)sent, (unsigned)before);

                //删除任务
                vTaskDelete(smp_task_handle);
            }

            if ((++sent % 64) == 0)
            {
                ESP_LOGI(
                    smp, "进度 %u / %u 字节（%u%%）", (unsigned)smp_data.offset, (unsigned)smp_data.total_size,
                    (unsigned)(smp_data.offset * 100 / smp_data.total_size)
                );
            }
        }

        ESP_LOGI(smp, "上传完成，共 %u 字节、%u 片", (unsigned)smp_data.offset, (unsigned)sent);
        smp_dfu_send_commend(&smp_tr, peer, SMP_IMAGE_STATE);
        smp_dfu_send_commend(&smp_tr, peer, SMP_RES);

        ESP_LOGI(smp, "SMP 流程结束");
    }
}

/**
 * @brief 任务入口
 *
 * @param arg 需要传对端设备信息
 */
static void dfu_task(void * arg)
{
    start_dfu((const struct peer *)arg);

    /* 清掉句柄，允许下次连接重新启动一次 DFU */
    smp_task_handle = NULL;
    vTaskDelete(NULL);
}

//创建任务
void smp_init(const struct peer * peer, uint32_t len)
{
    esp_log_level_set(smp, SMP_DFU_LOG_LEVEL);

    if (peer == NULL)
    {
        ESP_LOGE(smp, "smp_init: peer 为空（要等服务发现完成后再调用）");
        return;
    }
    if (len == 0)
    {
        ESP_LOGE(smp, "smp_init: 固件长度为 0（storage 里没有可用升级包）");
        return;
    }
    if (smp_task_handle != NULL)
    {
        ESP_LOGW(smp, "smp_init: DFU 任务已存在，忽略重复启动");
        return;
    }

    //获取固件大小
    smp_data.total_size = len;
    smp_data.offset = 0;
    smp_data.now_num = 0;

    ESP_LOGI(smp, "SMP DFU 启动：peer=%d，固件长度 %u 字节", peer->conn_handle, (unsigned)len);

    if (xTaskCreate(dfu_task, "dfu", 4096, (void *)peer, 5, &smp_task_handle) != pdPASS)
    {
        ESP_LOGE(smp, "创建任务失败");
    }
}

//发包接收逻辑：在任务中调用第一条命令发送同时获取信号量，
//在收到从机的回复并解析完数据后释放信号量，
//程序继续运行，直到要发送第二条命令，这时需要获取信号量，如果此前没有收到应答并解析，就阻塞等待，没等到就错误，等到信号量后就发送第二条命令。

//当对方断联，将对方的之前偏移与现有的偏移对比，一致则停止发送。
