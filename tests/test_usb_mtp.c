#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "usb_mtp_responder.h"

/* MTP container helpers */
#define MTP_TYPE_CMD  1U
#define MTP_TYPE_DATA 2U
#define MTP_TYPE_RESP 3U

#define MTP_OP_GET_DEVICE_INFO    0x1001U
#define MTP_OP_OPEN_SESSION       0x1002U
#define MTP_OP_CLOSE_SESSION      0x1003U
#define MTP_OP_GET_STORAGE_IDS    0x1004U
#define MTP_OP_GET_STORAGE_INFO   0x1005U
#define MTP_OP_GET_OBJECT_HANDLES 0x1007U
#define MTP_OP_GET_OBJECT_INFO    0x1008U
#define MTP_OP_GET_OBJECT         0x1009U
#define MTP_OP_DELETE_OBJECT      0x100BU
#define MTP_OP_SEND_OBJECT_INFO   0x100CU
#define MTP_OP_SEND_OBJECT        0x100DU

#define MTP_RC_OK                 0x2001U
#define MTP_RC_GENERAL_ERROR      0x2002U

typedef struct {
    uint8_t  data_pkt[32768];
    uint32_t data_len;
    bool     data_open;
    uint16_t resp_code;
    uint32_t resp_txid;
    uint32_t resp_params[5];
    uint32_t resp_nparams;
    int      dirty_count;
} test_bus_t;

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int bus_tx(void *ctx, const uint8_t *data, uint32_t len, bool end_of_transfer)
{
    test_bus_t *b = (test_bus_t *)ctx;
    if (b->data_open) {
        assert(b->data_len + len <= sizeof(b->data_pkt));
        memcpy(b->data_pkt + b->data_len, data, len);
        b->data_len += len;
        if (end_of_transfer) b->data_open = false;
        return 0;
    }
    if (len < 12U) {
        return -1;
    }
    uint16_t type = rd16(data + 4);
    uint16_t code = rd16(data + 6);
    uint32_t txid = rd32(data + 8);
    if (type == MTP_TYPE_DATA) {
        assert(len - 12U <= sizeof(b->data_pkt));
        memcpy(b->data_pkt, data + 12, len - 12U);
        b->data_len = len - 12U;
        b->data_open = !end_of_transfer;
    } else if (type == MTP_TYPE_RESP) {
        b->resp_code = code;
        b->resp_txid = txid;
        b->resp_nparams = (len - 12U) / 4U;
        for (uint32_t i = 0; i < b->resp_nparams && i < 5U; i++) {
            b->resp_params[i] = rd32(data + 12U + i * 4U);
        }
    }
    return 0;
}

static void bus_dirty(void *ctx)
{
    test_bus_t *b = (test_bus_t *)ctx;
    b->dirty_count++;
}

static void send_cmd(mtp_responder_t *m, test_bus_t *b, uint16_t op, uint32_t txid,
                     const uint32_t *params, uint32_t nparams)
{
    uint8_t pkt[32];
    uint32_t len = 12U + nparams * 4U;
    wr32(pkt + 0, len);
    wr16(pkt + 4, MTP_TYPE_CMD);
    wr16(pkt + 6, op);
    wr32(pkt + 8, txid);
    for (uint32_t i = 0; i < nparams; i++) {
        wr32(pkt + 12U + i * 4U, params[i]);
    }
    b->data_len = 0;
    b->resp_code = 0;
    b->resp_nparams = 0;
    mtp_responder_on_rx(m, pkt, len);
}

static void send_data(mtp_responder_t *m, uint16_t op, uint32_t txid,
                      const uint8_t *payload, uint32_t plen)
{
    uint8_t *pkt = (uint8_t *)malloc(12U + plen);
    assert(pkt != NULL);
    wr32(pkt + 0, 12U + plen);
    wr16(pkt + 4, MTP_TYPE_DATA);
    wr16(pkt + 6, op);
    wr32(pkt + 8, txid);
    if (plen > 0U) {
        memcpy(pkt + 12U, payload, plen);
    }
    /* Chunk into 64-byte USB Full-Speed bulk OUT packets to test reassembly */
    uint32_t off = 0;
    while (off < 12U + plen) {
        uint32_t n = (12U + plen) - off;
        if (n > 64U) n = 64U;
        mtp_responder_on_rx(m, pkt + off, n);
        off += n;
    }
    free(pkt);
}

static uint32_t build_obj_info(uint8_t *out, uint16_t fmt, uint32_t size, const char *name)
{
    memset(out, 0, 52U);
    wr32(out + 0, MTP_STORAGE_ID_MAIN);
    wr16(out + 4, fmt);
    wr32(out + 8, size);
    uint8_t *p = out + 52U;
    size_t nlen = strlen(name);
    *p++ = (uint8_t)(nlen + 1U);
    for (size_t i = 0; i < nlen; i++) {
        *p++ = (uint8_t)name[i];
        *p++ = 0U;
    }
    *p++ = 0U;
    *p++ = 0U;
    *p++ = 0U; /* capture date */
    *p++ = 0U; /* mod date */
    *p++ = 0U; /* keywords */
    return (uint32_t)(p - out);
}

int main(void)
{
    mtp_storage_ops_t stor;
    mtp_responder_t mtp;
    test_bus_t bus;

    memset(&bus, 0, sizeof(bus));
    mtp_ram_storage_reset();
    mtp_ram_storage_init(&stor);
    mtp_responder_init(&mtp, &stor, bus_tx, &bus, bus_dirty, &bus);

    /* 1. GetDeviceInfo */
    send_cmd(&mtp, &bus, MTP_OP_GET_DEVICE_INFO, 1U, NULL, 0U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(bus.data_len > 40U);

    /* 2. OpenSession */
    uint32_t sid = 1U;
    send_cmd(&mtp, &bus, MTP_OP_OPEN_SESSION, 2U, &sid, 1U);
    assert(bus.resp_code == MTP_RC_OK);

    /* 3. GetStorageIDs & GetStorageInfo */
    send_cmd(&mtp, &bus, MTP_OP_GET_STORAGE_IDS, 3U, NULL, 0U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(rd32(bus.data_pkt) == 1U);
    assert(rd32(bus.data_pkt + 4) == MTP_STORAGE_ID_MAIN);

    uint32_t stid = MTP_STORAGE_ID_MAIN;
    send_cmd(&mtp, &bus, MTP_OP_GET_STORAGE_INFO, 4U, &stid, 1U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(bus.data_len > 30U);

    /* 4. Create directory "operators" via SendObjectInfo (format 0x3001) */
    uint32_t p_mkdir[2] = { MTP_STORAGE_ID_MAIN, 0xFFFFFFFFUL };
    send_cmd(&mtp, &bus, MTP_OP_SEND_OBJECT_INFO, 5U, p_mkdir, 2U);
    uint8_t oi_buf[256];
    uint32_t oi_len = build_obj_info(oi_buf, 0x3001U, 0U, "operators");
    send_data(&mtp, MTP_OP_SEND_OBJECT_INFO, 5U, oi_buf, oi_len);
    assert(bus.resp_code == MTP_RC_OK);
    assert(bus.resp_nparams == 3U);
    uint32_t dir_handle = bus.resp_params[2];
    assert(dir_handle >= 1U);

    /* 5. Upload a 513-byte payload inside "operators/test.txt" */
    uint8_t payload[513];
    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 37U + 11U) & 0xFFU);
    }
    uint32_t p_send[2] = { MTP_STORAGE_ID_MAIN, dir_handle };
    send_cmd(&mtp, &bus, MTP_OP_SEND_OBJECT_INFO, 6U, p_send, 2U);
    oi_len = build_obj_info(oi_buf, 0x3004U, (uint32_t)sizeof(payload), "test.txt");
    send_data(&mtp, MTP_OP_SEND_OBJECT_INFO, 6U, oi_buf, oi_len);
    assert(bus.resp_code == MTP_RC_OK);
    uint32_t file_handle = bus.resp_params[2];
    assert(file_handle > dir_handle);

    send_cmd(&mtp, &bus, MTP_OP_SEND_OBJECT, 7U, NULL, 0U);
    send_data(&mtp, MTP_OP_SEND_OBJECT, 7U, payload, (uint32_t)sizeof(payload));
    assert(bus.resp_code == MTP_RC_OK);

    /* 6. GetObjectHandles for operators/ */
    uint32_t p_list[3] = { MTP_STORAGE_ID_MAIN, 0U, dir_handle };
    send_cmd(&mtp, &bus, MTP_OP_GET_OBJECT_HANDLES, 8U, p_list, 3U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(rd32(bus.data_pkt) == 1U);
    assert(rd32(bus.data_pkt + 4) == file_handle);

    /* 7. GetObject & verify byte-exact roundtrip */
    send_cmd(&mtp, &bus, MTP_OP_GET_OBJECT, 9U, &file_handle, 1U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(bus.data_len == sizeof(payload));
    assert(memcmp(bus.data_pkt, payload, sizeof(payload)) == 0);

    /* 7b. Upload & readback a 24,564-byte file (12 + 24564 = 24576 = 64B*384 exact multiple,
     * crossing multiple 8 KiB coalesced write flushes and testing dynamic mtp_responder_next_rx_size) */
    uint8_t big_payload[24564];
    for (size_t i = 0; i < sizeof(big_payload); i++) {
        big_payload[i] = (uint8_t)((i * 73U + 5U) & 0xFFU);
    }
    assert(mtp_responder_next_rx_size(&mtp, 4096U, 64U) == 64U);
    send_cmd(&mtp, &bus, MTP_OP_SEND_OBJECT_INFO, 12U, p_send, 2U);
    assert(mtp_responder_next_rx_size(&mtp, 4096U, 64U) == 64U);
    oi_len = build_obj_info(oi_buf, 0x3000U, (uint32_t)sizeof(big_payload), "big24k.bin");
    send_data(&mtp, MTP_OP_SEND_OBJECT_INFO, 12U, oi_buf, oi_len);
    assert(bus.resp_code == MTP_RC_OK);
    uint32_t big_handle = bus.resp_params[2];

    send_cmd(&mtp, &bus, MTP_OP_SEND_OBJECT, 13U, NULL, 0U);
    {
        uint32_t total_len = 12U + (uint32_t)sizeof(big_payload);
        uint8_t *pkt = (uint8_t *)malloc(total_len);
        assert(pkt != NULL);
        wr32(pkt + 0, total_len);
        wr16(pkt + 4, MTP_TYPE_DATA);
        wr16(pkt + 6, MTP_OP_SEND_OBJECT);
        wr32(pkt + 8, 13U);
        memcpy(pkt + 12U, big_payload, sizeof(big_payload));

        uint32_t off = 0;
        uint32_t batch_reads = 0;
        while (off < total_len) {
            uint32_t want = mtp_responder_next_rx_size(&mtp, 4096U, 64U);
            assert(want > 0U && want <= 4096U);
            if (want == 4096U) batch_reads++;
            uint32_t take = (total_len - off < want) ? (total_len - off) : want;
            mtp_responder_on_rx(&mtp, pkt + off, take);
            off += take;
        }
        assert(batch_reads >= 5U);
        free(pkt);
    }
    assert(bus.resp_code == MTP_RC_OK);
    assert(mtp_responder_next_rx_size(&mtp, 4096U, 64U) == 64U);

    send_cmd(&mtp, &bus, MTP_OP_GET_OBJECT, 14U, &big_handle, 1U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(bus.data_len == sizeof(big_payload));
    assert(memcmp(bus.data_pkt, big_payload, sizeof(big_payload)) == 0);

    /* 7b-err. Write failure propagation (RAM cap is 1 MiB -> 1.5 MiB upload must return GENERAL_ERROR) */
    send_cmd(&mtp, &bus, MTP_OP_SEND_OBJECT_INFO, 18U, p_send, 2U);
    oi_len = build_obj_info(oi_buf, 0x3000U, 1500000U, "toobig.bin");
    send_data(&mtp, MTP_OP_SEND_OBJECT_INFO, 18U, oi_buf, oi_len);
    assert(bus.resp_code == MTP_RC_OK);
    send_cmd(&mtp, &bus, MTP_OP_SEND_OBJECT, 19U, NULL, 0U);
    {
        uint8_t hdr_pkt[64];
        memset(hdr_pkt, 0xA5, sizeof(hdr_pkt));
        wr32(hdr_pkt + 0, 12U + 1500000U);
        wr16(hdr_pkt + 4, MTP_TYPE_DATA);
        wr16(hdr_pkt + 6, MTP_OP_SEND_OBJECT);
        wr32(hdr_pkt + 8, 19U);
        mtp_responder_on_rx(&mtp, hdr_pkt, sizeof(hdr_pkt));

        uint8_t zeros[4096];
        memset(zeros, 0x5A, sizeof(zeros));
        uint32_t sent = (uint32_t)(sizeof(hdr_pkt) - 12U);
        while (sent < 1500000U) {
            uint32_t chunk = (1500000U - sent > sizeof(zeros)) ? (uint32_t)sizeof(zeros) : (1500000U - sent);
            mtp_responder_on_rx(&mtp, zeros, chunk);
            sent += chunk;
        }
        assert(bus.resp_code == MTP_RC_GENERAL_ERROR);
    }

    /* 7c. GetObjectPropList (all 8 props incl. 0xDC03 & 0xDC41, and single prop) */
    uint32_t p_opl[5] = { big_handle, 0U, 0xFFFFFFFFUL, 0U, 0U };
    send_cmd(&mtp, &bus, 0x9805U, 15U, p_opl, 5U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(rd32(bus.data_pkt) == 8U);

    uint32_t p_opl_prot[5] = { big_handle, 0U, 0xDC03U, 0U, 0U };
    send_cmd(&mtp, &bus, 0x9805U, 16U, p_opl_prot, 5U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(rd32(bus.data_pkt) == 1U);

    /* 7d. GetPartialObject (0x101B) */
    uint32_t p_part[3] = { big_handle, 1000U, 5000U };
    send_cmd(&mtp, &bus, 0x101BU, 17U, p_part, 3U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(bus.data_len == 5000U);
    assert(bus.resp_nparams == 1U && bus.resp_params[0] == 5000U);
    assert(memcmp(bus.data_pkt, big_payload + 1000U, 5000U) == 0);

    /* 8. DeleteObject */
    send_cmd(&mtp, &bus, MTP_OP_DELETE_OBJECT, 10U, &file_handle, 1U);
    assert(bus.resp_code == MTP_RC_OK);

    /* 9. Live writes/deletes already triggered immediate hot-reload notifications */
    assert(bus.dirty_count >= 2);
    int before_close = bus.dirty_count;
    send_cmd(&mtp, &bus, MTP_OP_CLOSE_SESSION, 11U, NULL, 0U);
    assert(bus.resp_code == MTP_RC_OK);
    assert(bus.dirty_count == before_close);

    printf("test_usb_mtp: ALL PASSED\n");
    return 0;
}
