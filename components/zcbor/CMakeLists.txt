# zcbor 0.9.1 —— CBOR 编解码库（Nordic 出品，mcumgr / SMP 的序列化基础）
#
# 源码直接取自 nRF Connect SDK v3.4.1：
#   C:/ncs/v3.4.1/modules/lib/zcbor/include/  → 本目录 *.h
#   C:/ncs/v3.4.1/modules/lib/zcbor/src/      → 本目录 *.c
# 为了少一层路径，include 与 src 平铺在同一个目录里。
#
# 特性：纯 C99、无外部依赖、不需要 Kconfig（ZCBOR_ASSERTS 未定义时断言全部编空）。
# 使用方：main（PRIV_REQUIRES zcbor），以及以后的 smp_dfu。
idf_component_register(SRCS "zcbor_bulk.c" "zcbor_common.c"
                            "zcbor_encode.c"
                            "zcbor_decode.c"
                            "zcbor_print.c"
                            "zcbor_bulk.c"
                           
                       INCLUDE_DIRS "."
                       PRIV_REQUIRES log)
