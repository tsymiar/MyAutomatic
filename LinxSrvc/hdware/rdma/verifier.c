#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <pthread.h>
#include <rdma/rdma_cma.h>
#include <infiniband/verbs.h>
#include <arpa/inet.h>

#define RDMA_SERVER_PORT "12345"
#define SERVER_BUFFER_SIZE 1024
#define SERVER_QUEUE_DEPTH 5

/* Private data shared with the client for RDMA writes. */
struct remote_mem {
    uint64_t addr;
    uint32_t rkey;
};

struct context {
    struct ibv_mr* mr;
    char* buff;
    struct rdma_cm_id* id;
    struct context* next; // For managing multiple connections
};

static volatile int keep_running = 1;
static struct context* ctx_list = NULL; // Head of the connection context list
static pthread_mutex_t ctx_list_lock = PTHREAD_MUTEX_INITIALIZER; // Mutex for thread safety

void int_handler(int dummy)
{
    (void)dummy;
    keep_running = 0;
}

// Macros to check the return value for pointer or integer functions
#define CHECK_INT(fn, msg) do { \
    if ((fn) != 0) { \
        fprintf(stderr, "Error: %s (%s:%d) - %s\n", msg, __FILE__, __LINE__, strerror(errno)); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

#define CHECK_PTR(ptr, msg) do { \
    if (!(ptr)) { \
        fprintf(stderr, "Error: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
        perror("Details"); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

/* Custom implementation of rdma_reg_msgs using ibv_reg_mr. */
struct ibv_mr* rdma_reg_msgs(struct rdma_cm_id* id, void* buf, size_t length)
{
    return ibv_reg_mr(id->pd, buf, length,
        IBV_ACCESS_LOCAL_WRITE |
        IBV_ACCESS_REMOTE_WRITE |
        IBV_ACCESS_REMOTE_READ);
}

// Helper function to free resources
static void cleanup_context(struct context* ctx)
{
    if (!ctx)
        return;
    if (ctx->id)
        rdma_destroy_id(ctx->id);
    if (ctx->mr)
        ibv_dereg_mr(ctx->mr);
    free(ctx->buff);
    free(ctx);
}

static void verify_buffer(const struct context* ctx)
{
    int i;
    for (i = 0; i < SERVER_BUFFER_SIZE; i++) {
        if (ctx->buff[i] != 'A') {
            printf("RDMA write verification failed at byte %d\n", i);
            return;
        }
    }
    printf("RDMA write verified: %d bytes received\n", SERVER_BUFFER_SIZE);
}

static void add_context(struct context* ctx)
{
    pthread_mutex_lock(&ctx_list_lock);
    ctx->next = ctx_list;
    ctx_list = ctx;
    pthread_mutex_unlock(&ctx_list_lock);
}

static void remove_context(struct context* ctx)
{
    pthread_mutex_lock(&ctx_list_lock);
    struct context** current = &ctx_list;
    while (*current) {
        if (*current == ctx) {
            *current = ctx->next;
            break;
        }
        current = &(*current)->next;
    }
    pthread_mutex_unlock(&ctx_list_lock);
}

static void handle_cm_event(struct rdma_event_channel* ec)
{
    while (keep_running) {
        struct rdma_cm_event* event = NULL;
        struct context* ctx = NULL;
        struct context* to_cleanup = NULL;

        if (rdma_get_cm_event(ec, &event)) {
            fprintf(stderr, "fails to get CM event, exiting event loop\n");
            break;
        }

        switch (event->event) {
        case RDMA_CM_EVENT_CONNECT_REQUEST: {
            struct remote_mem remote;
            struct rdma_conn_param param;
            printf("Client connection request\n");
            ctx = malloc(sizeof(struct context));
            CHECK_PTR(ctx, "fails to allocate context");
            memset(ctx, 0, sizeof(*ctx));
            ctx->id = event->id;
            ctx->id->context = ctx;

            ctx->buff = malloc(SERVER_BUFFER_SIZE);
            CHECK_PTR(ctx->buff, "fails to allocate buffer");
            memset(ctx->buff, 0, SERVER_BUFFER_SIZE);

            ctx->mr = rdma_reg_msgs(ctx->id, ctx->buff, SERVER_BUFFER_SIZE);
            if (!ctx->mr) {
                fprintf(stderr, "Memory registration fails\n");
                to_cleanup = ctx;
                break;
            }

            remote.addr = (uint64_t)(uintptr_t)ctx->buff;
            remote.rkey = ctx->mr->rkey;
            memset(&param, 0, sizeof(param));
            param.responder_resources = 1;
            param.private_data = &remote;
            param.private_data_len = sizeof(remote);
            if (rdma_accept(ctx->id, &param)) {
                fprintf(stderr, "Failed to accept connection\n");
                to_cleanup = ctx;
                break;
            }
            add_context(ctx);
            break;
        }
        case RDMA_CM_EVENT_ESTABLISHED:
            printf("Connection established, waiting for client writes\n");
            break;
        case RDMA_CM_EVENT_DISCONNECTED:
            printf("Connection disconnected\n");
            ctx = event->id->context;
            if (ctx) {
                verify_buffer(ctx);
                remove_context(ctx);
                to_cleanup = ctx;
            }
            break;
        default:
            fprintf(stderr, "Unhandled event: %s\n", rdma_event_str(event->event));
            break;
        }
        rdma_ack_cm_event(event);
        cleanup_context(to_cleanup);
    }
}

static int parse_number(const char* text, int min, int max, int* value)
{
    char* end = NULL;
    long parsed = strtol(text, &end, 10);
    if (*end != '\0' || parsed < min || parsed > max)
        return -1;
    *value = (int)parsed;
    return 0;
}

int main(int argc, char* argv[])
{
    const char* port = (argc > 1) ? argv[1] : RDMA_SERVER_PORT;
    int queue_depth = SERVER_QUEUE_DEPTH;
    int port_val = 0;
    struct rdma_event_channel* ec = NULL;
    struct rdma_cm_id* listen_id = NULL;
    struct sockaddr_in addr;

    if (parse_number(port, 1, 65535, &port_val)) {
        fprintf(stderr, "Invalid port: %s\n", port);
        return EXIT_FAILURE;
    }
    if (argc > 2 && parse_number(argv[2], 1, 128, &queue_depth)) {
        fprintf(stderr, "Invalid queue depth: %s\n", argv[2]);
        return EXIT_FAILURE;
    }

    // Install signal handler for interrupts
    signal(SIGINT, int_handler);

    // Enumerate RDMA devices
    struct ibv_device** dev_list = ibv_get_device_list(NULL);
    CHECK_PTR(dev_list, "fails to get RDMA device list");

    printf("Available RDMA devices:\n");
    for (struct ibv_device** dev = dev_list; *dev != NULL; ++dev) {
        printf("  - %s\n", ibv_get_device_name(*dev));
    }
    // Free the device list after use
    ibv_free_device_list(dev_list);

    // Create event channel
    ec = rdma_create_event_channel();
    CHECK_PTR(ec, "fails to create event channel");
    CHECK_INT(rdma_create_id(ec, &listen_id, NULL, RDMA_PS_TCP), "fails to create ID");

    // Bind address
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port_val);
    CHECK_INT(rdma_bind_addr(listen_id, (struct sockaddr*)&addr), "fails to bind address");
    CHECK_INT(rdma_listen(listen_id, queue_depth), "fails to listen");

    printf("Server listening on port %d with queue depth %d...\n", port_val, queue_depth);

    // Enter event loop
    handle_cm_event(ec);

    // Clean up before exiting
    while (ctx_list) {
        struct context* ctx = ctx_list;
        ctx_list = ctx_list->next;
        cleanup_context(ctx);
    }
    rdma_destroy_id(listen_id);
    rdma_destroy_event_channel(ec);

    printf("Server terminated.\n");
    return 0;
}
