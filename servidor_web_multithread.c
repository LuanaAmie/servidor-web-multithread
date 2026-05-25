
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT 8080
#define DEFAULT_WORKERS 4
#define MAX_WORKERS 64
#define QUEUE_SIZE 128
#define BACKLOG 128
#define BUFFER_SIZE 4096
#define PATH_SIZE 1024

static char web_root[PATH_SIZE] = "./www";
static FILE *log_file = NULL;
static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;

/* ---------------- Fila circular de sockets ---------------- */
typedef struct {
    int items[QUEUE_SIZE];
    int front;
    int rear;
    int count;
    pthread_mutex_t mutex;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
} socket_queue_t;

static socket_queue_t queue;

static void queue_init(socket_queue_t *q) {
    q->front = 0;
    q->rear = 0;
    q->count = 0;
    pthread_mutex_init(&q->mutex, NULL);
    pthread_cond_init(&q->not_empty, NULL);
    pthread_cond_init(&q->not_full, NULL);
}

static void enqueue(socket_queue_t *q, int client_fd) {
    pthread_mutex_lock(&q->mutex);

    while (q->count == QUEUE_SIZE) {
        pthread_cond_wait(&q->not_full, &q->mutex);
    }

    q->items[q->rear] = client_fd;
    q->rear = (q->rear + 1) % QUEUE_SIZE;
    q->count++;

    pthread_cond_signal(&q->not_empty);
    pthread_mutex_unlock(&q->mutex);
}

static int dequeue(socket_queue_t *q) {
    pthread_mutex_lock(&q->mutex);

    while (q->count == 0) {
        pthread_cond_wait(&q->not_empty, &q->mutex);
    }

    int client_fd = q->items[q->front];
    q->front = (q->front + 1) % QUEUE_SIZE;
    q->count--;

    pthread_cond_signal(&q->not_full);
    pthread_mutex_unlock(&q->mutex);
    return client_fd;
}

/* ---------------- Utilitarios ---------------- */
static void current_time(char *buffer, size_t size) {
    time_t now = time(NULL);
    struct tm tm_info;
    localtime_r(&now, &tm_info);
    strftime(buffer, size, "%Y-%m-%d %H:%M:%S", &tm_info);
}

static void write_log(const char *fmt, ...) {
    pthread_mutex_lock(&log_mutex);

    char time_buffer[32];
    current_time(time_buffer, sizeof(time_buffer));

    if (log_file == NULL) {
        log_file = fopen("access.log", "a");
    }

    if (log_file != NULL) {
        fprintf(log_file, "[%s] ", time_buffer);
        va_list args;
        va_start(args, fmt);
        vfprintf(log_file, fmt, args);
        va_end(args);
        fprintf(log_file, "\n");
        fflush(log_file);
    }

    printf("[%s] ", time_buffer);
    va_list args2;
    va_start(args2, fmt);
    vprintf(fmt, args2);
    va_end(args2);
    printf("\n");

    pthread_mutex_unlock(&log_mutex);
}

static const char *mime_type(const char *path) {
    const char *ext = strrchr(path, '.');
    if (ext == NULL) return "application/octet-stream";

    if (strcmp(ext, ".html") == 0 || strcmp(ext, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcmp(ext, ".css") == 0) return "text/css; charset=utf-8";
    if (strcmp(ext, ".js") == 0) return "application/javascript; charset=utf-8";
    if (strcmp(ext, ".png") == 0) return "image/png";
    if (strcmp(ext, ".jpg") == 0 || strcmp(ext, ".jpeg") == 0) return "image/jpeg";
    if (strcmp(ext, ".gif") == 0) return "image/gif";
    if (strcmp(ext, ".txt") == 0) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

static void send_all(int fd, const void *data, size_t len) {
    const char *ptr = (const char *)data;
    while (len > 0) {
        ssize_t sent = send(fd, ptr, len, 0);
        if (sent <= 0) return;
        ptr += sent;
        len -= (size_t)sent;
    }
}

static void send_error(int client_fd, int status, const char *status_text, const char *message) {
    char body[BUFFER_SIZE];
    snprintf(body, sizeof(body),
             "<!DOCTYPE html>\n"
             "<html lang=\"pt-br\">\n"
             "<head><meta charset=\"UTF-8\"><title>%d %s</title></head>\n"
             "<body><h1>%d - %s</h1><p>%s</p></body>\n"
             "</html>\n",
             status, status_text, status, status_text, message);

    char header[BUFFER_SIZE];
    snprintf(header, sizeof(header),
             "HTTP/1.1 %d %s\r\n"
             "Content-Type: text/html; charset=utf-8\r\n"
             "Content-Length: %zu\r\n"
             "Connection: close\r\n"
             "\r\n",
             status, status_text, strlen(body));

    send_all(client_fd, header, strlen(header));
    send_all(client_fd, body, strlen(body));
}

static int is_safe_path(const char *path) {
    if (strstr(path, "..") != NULL) return 0;
    if (path[0] != '/') return 0;
    return 1;
}

static void build_file_path(const char *request_path, char *file_path, size_t size) {
    if (strcmp(request_path, "/") == 0) {
        snprintf(file_path, size, "%s/index.html", web_root);
    } else {
        snprintf(file_path, size, "%s%s", web_root, request_path);
    }
}

static int send_file(int client_fd, const char *file_path) {
    struct stat st;
    if (stat(file_path, &st) < 0 || S_ISDIR(st.st_mode)) {
        send_error(client_fd, 404, "Not Found", "Arquivo solicitado nao encontrado.");
        return 404;
    }

    int file_fd = open(file_path, O_RDONLY);
    if (file_fd < 0) {
        send_error(client_fd, 500, "Internal Server Error", "Erro ao abrir o arquivo no servidor.");
        return 500;
    }

    char header[BUFFER_SIZE];
    snprintf(header, sizeof(header),
             "HTTP/1.1 200 OK\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %ld\r\n"
             "Connection: close\r\n"
             "\r\n",
             mime_type(file_path), (long)st.st_size);

    send_all(client_fd, header, strlen(header));

    char buffer[BUFFER_SIZE];
    ssize_t bytes_read;
    while ((bytes_read = read(file_fd, buffer, sizeof(buffer))) > 0) {
        send_all(client_fd, buffer, (size_t)bytes_read);
    }

    close(file_fd);
    return 200;
}

/* ---------------- Processamento de cada cliente ---------------- */
static void handle_client(int client_fd, struct sockaddr_in client_addr) {
    struct timeval timeout;
    timeout.tv_sec = 5;
    timeout.tv_usec = 0;
    setsockopt(client_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    char request[BUFFER_SIZE];
    ssize_t bytes = recv(client_fd, request, sizeof(request) - 1, 0);
    if (bytes <= 0) {
        write_log("Cliente desconectou ou timeout antes de enviar requisicao");
        close(client_fd);
        return;
    }
    request[bytes] = '\0';

    char method[16], path[PATH_SIZE], version[32];
    if (sscanf(request, "%15s %1023s %31s", method, path, version) != 3) {
        send_error(client_fd, 400, "Bad Request", "Requisicao HTTP mal formada.");
        close(client_fd);
        return;
    }

    int status;
    if (strcmp(method, "GET") != 0) {
        send_error(client_fd, 405, "Method Not Allowed", "Este servidor aceita apenas o metodo GET.");
        status = 405;
    } else if (!is_safe_path(path)) {
        send_error(client_fd, 403, "Forbidden", "Caminho de arquivo nao permitido.");
        status = 403;
    } else {
        char file_path[PATH_SIZE];
        build_file_path(path, file_path, sizeof(file_path));
        status = send_file(client_fd, file_path);
    }

    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &(client_addr.sin_addr), ip, sizeof(ip));
    write_log("cliente=%s metodo=%s caminho=%s status=%d thread=%lu",
              ip, method, path, status, (unsigned long)pthread_self());

    close(client_fd);
}

static void *worker_thread(void *arg) {
    (void)arg;

    while (1) {
        int client_fd = dequeue(&queue);

        struct sockaddr_in peer_addr;
        socklen_t peer_len = sizeof(peer_addr);
        memset(&peer_addr, 0, sizeof(peer_addr));
        getpeername(client_fd, (struct sockaddr *)&peer_addr, &peer_len);

        handle_client(client_fd, peer_addr);
    }

    return NULL;
}

/* ---------------- Main / Dispatcher ---------------- */
int main(int argc, char *argv[]) {
    signal(SIGPIPE, SIG_IGN);

    int port = DEFAULT_PORT;
    int worker_count = DEFAULT_WORKERS;

    if (argc >= 2) port = atoi(argv[1]);
    if (argc >= 3) worker_count = atoi(argv[2]);
    if (argc >= 4) {
        strncpy(web_root, argv[3], sizeof(web_root) - 1);
        web_root[sizeof(web_root) - 1] = '\0';
    }

    if (port <= 0 || port > 65535) {
        fprintf(stderr, "Porta invalida. Use um valor entre 1 e 65535.\n");
        return 1;
    }
    if (worker_count <= 0 || worker_count > MAX_WORKERS) {
        fprintf(stderr, "Quantidade de threads invalida. Use entre 1 e %d.\n", MAX_WORKERS);
        return 1;
    }

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        perror("socket");
        return 1;
    }

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons((uint16_t)port);

    if (bind(server_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        perror("bind");
        close(server_fd);
        return 1;
    }

    if (listen(server_fd, BACKLOG) < 0) {
        perror("listen");
        close(server_fd);
        return 1;
    }

    queue_init(&queue);

    pthread_t workers[MAX_WORKERS];
    for (int i = 0; i < worker_count; i++) {
        if (pthread_create(&workers[i], NULL, worker_thread, NULL) != 0) {
            perror("pthread_create");
            close(server_fd);
            return 1;
        }
        pthread_detach(workers[i]);
    }

    write_log("Servidor iniciado na porta %d com %d threads. Pasta raiz: %s", port, worker_count, web_root);
    printf("Acesse: http://localhost:%d/\n", port);

    while (1) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_len);

        if (client_fd < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            continue;
        }

        enqueue(&queue, client_fd);
    }

    close(server_fd);
    if (log_file != NULL) fclose(log_file);
    return 0;
}
