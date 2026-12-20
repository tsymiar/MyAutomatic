/* cspell:ignore rdma rdma_cma infiniband ibverbs rkey lkey dereg qp cq conn_id ec */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <rdma/rdma_cma.h>
#include <infiniband/verbs.h>

#define DEFAULT_SERVER_IP "127.0.0.1"  // default server IP; change if needed
#define DEFAULT_PORT "12345"
#define DEFAULT_BUFFER_SIZE 1024
#define RESOLVE_TIMEOUT_MS 2000

/* Private data from the server: address and key of its buffer. */
struct remote_mem {
    uint64_t addr;
    uint32_t rkey;
};

struct context {
    struct ibv_mr* local_mr;
    char* local_buffer;
    struct rdma_cm_id* id;
    int written;
};

static int parse_port(const char* text, uint16_t* port)
{
    char* end = NULL;
    long value = strtol(text, &end, 10);
    if (*end != '\0' || value < 1 || value > 65535)
        return -1;
    *port = (uint16_t)value;
    return 0;
}

static int prepare_connection(struct context* ctx, const char* ip, const char* port)
{
    struct sockaddr_in addr;
    uint16_t port_num;
    struct rdma_conn_param param = { 0 };

    if (parse_port(port, &port_num)) {
        fprintf(stderr, "Invalid port: %s\n", port);
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port_num);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid server address: %s\n", ip);
        return -1;
    }

    /* The CM requires address and route resolution before connect. */
    if (rdma_resolve_addr(ctx->id, NULL, (struct sockaddr*)&addr, RESOLVE_TIMEOUT_MS)) {
        perror("rdma_resolve_addr");
        return -1;
    }
    if (rdma_resolve_route(ctx->id, RESOLVE_TIMEOUT_MS)) {
        perror("rdma_resolve_route");
        return -1;
    }

    ctx->local_buffer = malloc(DEFAULT_BUFFER_SIZE);
    if (!ctx->local_buffer) {
        perror("malloc");
        return -1;
    }
    memset(ctx->local_buffer, 'A', DEFAULT_BUFFER_SIZE);
    ctx->local_mr = ibv_reg_mr(ctx->id->pd, ctx->local_buffer, DEFAULT_BUFFER_SIZE,
        IBV_ACCESS_LOCAL_WRITE);
    if (!ctx->local_mr) {
        fprintf(stderr, "Local memory registration failed\n");
        return -1;
    }
    if (rdma_connect(ctx->id, &param)) {
        perror("rdma_connect");
        return -1;
    }
    return 0;
}

static int post_rdma_write(struct context* ctx, const struct remote_mem* remote)
{
    struct ibv_sge sge = {
        .addr = (uintptr_t)ctx->local_buffer,
        .length = DEFAULT_BUFFER_SIZE,
        .lkey = ctx->local_mr->lkey,
    };
    struct ibv_send_wr wr = {
        .wr_id = 1,
        .sg_list = &sge,
        .num_sge = 1,
        .opcode = IBV_WR_RDMA_WRITE,
        .send_flags = IBV_SEND_SIGNALED,
        .wr.rdma = {
            .remote_addr = remote->addr,
            .rkey = remote->rkey,
        },
    };
    struct ibv_send_wr* bad_wr = NULL;
    struct ibv_wc wc;
    int polled;

    if (ibv_post_send(ctx->id->qp, &wr, &bad_wr)) {
        fprintf(stderr, "ibv_post_send failed\n");
        return -1;
    }
    do {
        polled = ibv_poll_cq(ctx->id->send_cq, 1, &wc);
        if (polled < 0) {
            fprintf(stderr, "ibv_poll_cq failed\n");
            return -1;
        }
    } while (polled == 0);
    if (wc.status != IBV_WC_SUCCESS) {
        fprintf(stderr, "RDMA write failed: %s\n", ibv_wc_status_str(wc.status));
        return -1;
    }
    printf("Data written successfully!\n");
    return 0;
}

static int run_events(struct rdma_event_channel* ec, struct context* ctx)
{
    int done = 0;
    int result = 0;

    while (!done) {
        struct rdma_cm_event* event = NULL;
        if (rdma_get_cm_event(ec, &event)) {
            perror("rdma_get_cm_event");
            return -1;
        }
        switch (event->event) {
        case RDMA_CM_EVENT_ESTABLISHED: {
            struct remote_mem remote;
            if (event->param.conn.private_data_len < sizeof(remote)) {
                fprintf(stderr, "Server sent incomplete memory info\n");
                result = -1;
            } else {
                memcpy(&remote, event->param.conn.private_data, sizeof(remote));
                if (post_rdma_write(ctx, &remote) == 0)
                    ctx->written = 1;
                else
                    result = -1;
            }
            rdma_disconnect(ctx->id);
            break;
        }
        case RDMA_CM_EVENT_DISCONNECTED:
            done = 1;
            break;
        case RDMA_CM_EVENT_ADDR_ERROR:
        case RDMA_CM_EVENT_ROUTE_ERROR:
        case RDMA_CM_EVENT_CONNECT_ERROR:
        case RDMA_CM_EVENT_UNREACHABLE:
        case RDMA_CM_EVENT_REJECTED:
            fprintf(stderr, "Connection failed: %s\n", rdma_event_str(event->event));
            result = -1;
            done = 1;
            break;
        default:
            break;
        }
        rdma_ack_cm_event(event);
    }
    return result;
}

int main(int argc, char* argv[])
{
    const char* ip = (argc > 1) ? argv[1] : DEFAULT_SERVER_IP;
    const char* port = (argc > 2) ? argv[2] : DEFAULT_PORT;
    struct rdma_event_channel* ec = NULL;
    struct context ctx = { 0 };
    int status = EXIT_FAILURE;

    ec = rdma_create_event_channel();
    if (!ec) {
        perror("rdma_create_event_channel");
        goto out;
    }
    if (rdma_create_id(ec, &ctx.id, NULL, RDMA_PS_TCP)) {
        perror("rdma_create_id");
        goto out;
    }
    if (prepare_connection(&ctx, ip, port))
        goto out;
    if (run_events(ec, &ctx))
        goto out;
    status = EXIT_SUCCESS;

out:
    if (ctx.local_mr)
        ibv_dereg_mr(ctx.local_mr);
    free(ctx.local_buffer);
    if (ctx.id)
        rdma_destroy_id(ctx.id);
    if (ec)
        rdma_destroy_event_channel(ec);
    return status;
}
