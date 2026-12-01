#ifndef SMP_DFU_H
#define SMP_DFU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "host/ble_att.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "esp_err.h"

/** SMP service UUID value：128 位 UUID 要按"小端"逐字节写满 16 个 */
#define SMP_BT_SVC_UUID_VAL \
	BLE_UUID128_DECLARE(0x84, 0xaa, 0x60, 0x74, 0x52, 0x8a, 0x8b, 0x86, \
	                    0xd3, 0x4c, 0xb7, 0x1d, 0x1d, 0xdc, 0x53, 0x8d)

/** SMP characteristic UUID value */
#define SMP_BT_CHR_UUID_VAL \
	BLE_UUID128_DECLARE(0x48, 0x7c, 0x99, 0x74, 0x11, 0x26, 0x9e, 0xae, \
	                    0x01, 0x4e, 0xce, 0xfb, 0x28, 0x78, 0x2e, 0xda)

/*op 操作码*/
#define OP_READ_REQUEST 	0		//指令
#define OP_READ_RESPONDSE 	1		//应答
#define OP_WRITE_REQUEST 	2
#define OP_WRITE_RESPONDSE 	3
/* mcumgr 组号 */
#define GROUP_OS            0
#define GROUP_IMAGE         1
/* mcumgr 命令号 */
#define ID_OS_PARAMS        6
#define ID_OS_RESET         5
#define ID_IMG_STATE        0
#define ID_IMG_UPLOAD       1

struct peer;

typedef enum
{
	SMP_ACK_LEN,			//询问CBOR 载荷
	SMP_IMAGE_UPLOADEM,		//升级的主体
	SMP_IMAGE_STATE,		//把 slot 里 image 的 hash 拿出来
	SMP_TEST,				//给这个 image 写 magic 字段	
	SMP_RES,				//先回响应再复位
}dfu_state_t;

/** @brief Header used internally by dfu_smp.
 */
typedef struct
{
	/** Operation. */
	uint8_t op;
	/** Operational flags. */
	uint8_t flags;
	/** Payload length high byte. */
	uint8_t len_h8;
	/** Payload length low byte. */
	uint8_t len_l8;
	/** Group ID high byte. */
	uint8_t group_h8;
	/** Group ID low byte. */
	uint8_t group_l8;
	/** Sequence number. */
	uint8_t seq;
	/** Command ID. */
	uint8_t id;
}bt_dfu_smp_header_t;

typedef struct
{
    bt_dfu_smp_header_t head;	//包头
    uint8_t payload[256];		//cbor编码的数据
}smp_data_t;

typedef struct 
{
	smp_data_t *data;
	uint8_t payload_len;
}smp_tr_data_t ;

/** @brief SMP应答包当前接收状态
 */
typedef struct 
{
	uint8_t now_num;
	/** @brief 应答包总长度
	 *
	 *  应答包预期总大小。
	 *  该值从应答包首部的SMP包头中解析获取。
	 */
	size_t total_size;
	/** @brief 当前数据分片的偏移地址 */
	size_t offset;
	/** @brief 当前分片的数据长度 */
	size_t chunk_size;
	/** @brief 分片数据指针 */
	uint8_t *data;
} bt_dfu_smp_rsp_state_t;

extern SemaphoreHandle_t xSemaphore;

/**
 * @brief 开启mpDFU服务
 * 
 * @param peer 对端设备信息（服务发现完成后才有值，不能传 NULL）
 * @param len  固件总字节数（例如 198884）。注意必须是 32 位：
 *             原来写 uint8_t，194KB 的包会被截成 228 字节，上传第一片就结束。
 */
void smp_init(const struct peer *peer, uint32_t len);

/**
 * @brief 收到对端通知时调用
 * 
 * @param buf 数据缓冲区
 * @param len 数据长度
 */
void msp_dfu_get_notify(uint8_t *buf, uint16_t len);

#endif
