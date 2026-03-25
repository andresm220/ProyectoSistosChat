/*
 * servidor.c
 * Servidor de chat — Sistemas Operativos UVG 2026
 * Uso: ./servidor <puerto>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <signal.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include "protocolo.h"

/* ── Capacidad máxima de clientes simultáneos ── */
#define MAX_CLIENTS 100

/* ── Estructura que representa un cliente conectado ── */
typedef struct {
    char    username[32];          /* nombre de usuario            */
    char    ip[INET_ADDRSTRLEN];   /* dirección IP (hasta 16 chars)*/
    char    status[16];            /* ACTIVE / BUSY / INACTIVE     */
    int     sockfd;                /* descriptor del socket        */
    int     activo;                /* 1 = conectado, 0 = libre     */
    time_t  ultimo_mensaje;        /* timestamp del último paquete */
} Cliente;

/* ── Variables globales del servidor ── */
Cliente         lista[MAX_CLIENTS];
int             num_clientes = 0;
pthread_mutex_t mutex_lista  = PTHREAD_MUTEX_INITIALIZER;

/* ── Prototipos ── */
void  send_packet       (int sockfd, ChatPacket *pkt);
void  broadcast_packet  (ChatPacket *pkt, int exclude_fd);
int   find_client_by_name(const char *username);
int   find_client_by_fd (int sockfd);
void  remove_client     (int sockfd);
void  send_user_list    (int sockfd, const char *requester);
void  send_user_info    (int sockfd, const char *target, const char *requester);
void *handle_client     (void *arg);
void *inactivity_monitor(void *arg);

/* ──────────────────────────────────────────
   send_packet: envía un ChatPacket completo
   ────────────────────────────────────────── */
void send_packet(int sockfd, ChatPacket *pkt) {
    send(sockfd, pkt, sizeof(ChatPacket), 0);
}

/* ──────────────────────────────────────────────────────────────
   broadcast_packet: envía un paquete a TODOS los clientes activos.
   exclude_fd = -1  → envía a todos sin excepción
   exclude_fd = fd  → salta ese socket (útil para CMD_LOGOUT)
   ────────────────────────────────────────────────────────────── */
void broadcast_packet(ChatPacket *pkt, int exclude_fd) {
    pthread_mutex_lock(&mutex_lista);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (lista[i].activo && lista[i].sockfd != exclude_fd) {
            send(lista[i].sockfd, pkt, sizeof(ChatPacket), 0);
        }
    }
    pthread_mutex_unlock(&mutex_lista);
}

/* ──────────────────────────────────────────────────────────
   find_client_by_name: busca un cliente por username.
   Retorna el índice en lista[] o -1 si no existe.
   IMPORTANTE: llamar con mutex tomado para evitar race conditions.
   ────────────────────────────────────────────────────────── */
int find_client_by_name(const char *username) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (lista[i].activo && strcmp(lista[i].username, username) == 0) {
            return i;
        }
    }
    return -1;
}

/* ──────────────────────────────────────────────────────────
   find_client_by_fd: busca un cliente por su socket fd.
   Retorna el índice en lista[] o -1 si no existe.
   ────────────────────────────────────────────────────────── */
int find_client_by_fd(int sockfd) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (lista[i].activo && lista[i].sockfd == sockfd) {
            return i;
        }
    }
    return -1;
}

/* ──────────────────────────────────────────────────────────
   send_user_list: construye la lista de usuarios y la envía
   al cliente solicitante en formato "alice,ACTIVE;bob,BUSY;"
   ────────────────────────────────────────────────────────── */
void send_user_list(int sockfd, const char *requester) {
    ChatPacket pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.command = CMD_USER_LIST;
    strncpy(pkt.sender, "SERVER", 31);
    strncpy(pkt.target, requester, 31);

    char list_str[957] = {0};

    pthread_mutex_lock(&mutex_lista);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (lista[i].activo) {
            char entry[64];
            snprintf(entry, sizeof(entry), "%s,%s;", lista[i].username, lista[i].status);
            strncat(list_str, entry, sizeof(list_str) - strlen(list_str) - 1);
        }
    }
    pthread_mutex_unlock(&mutex_lista);

    strncpy(pkt.payload, list_str, 956);
    pkt.payload_len = (uint16_t)strlen(pkt.payload);
    send_packet(sockfd, &pkt);
}

/* ──────────────────────────────────────────────────────────
   send_user_info: responde con "IP,STATUS" del usuario target.
   Si no existe, manda CMD_ERROR.
   ────────────────────────────────────────────────────────── */
void send_user_info(int sockfd, const char *target, const char *requester) {
    ChatPacket pkt;
    memset(&pkt, 0, sizeof(pkt));
    strncpy(pkt.sender, "SERVER", 31);
    strncpy(pkt.target, requester, 31);

    pthread_mutex_lock(&mutex_lista);
    int idx = find_client_by_name(target);
    if (idx == -1) {
        pthread_mutex_unlock(&mutex_lista);
        pkt.command = CMD_ERROR;
        strncpy(pkt.payload, "Usuario no conectado", 956);
        pkt.payload_len = (uint16_t)strlen(pkt.payload);
        send_packet(sockfd, &pkt);
        return;
    }
    char info[64];
    snprintf(info, sizeof(info), "%s,%s", lista[idx].ip, lista[idx].status);
    pthread_mutex_unlock(&mutex_lista);

    pkt.command = CMD_USER_INFO;
    strncpy(pkt.payload, info, 956);
    pkt.payload_len = (uint16_t)strlen(pkt.payload);
    send_packet(sockfd, &pkt);
}

/* ──────────────────────────────────────────────────────────────────────
   inactivity_monitor: thread que corre cada 10 segundos y revisa
   si algún cliente lleva más de INACTIVITY_TIMEOUT segundos sin enviar.
   Si es así, le cambia el status a INACTIVE y lo notifica.
   ────────────────────────────────────────────────────────────────────── */
void *inactivity_monitor(void *arg) {
    (void)arg;
    while (1) {
        sleep(10);
        time_t now = time(NULL);

        pthread_mutex_lock(&mutex_lista);
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (!lista[i].activo) continue;
            if (strcmp(lista[i].status, STATUS_INACTIVO) == 0) continue;

            if (now - lista[i].ultimo_mensaje >= INACTIVITY_TIMEOUT) {
                strncpy(lista[i].status, STATUS_INACTIVO, 15);

                ChatPacket notif;
                memset(&notif, 0, sizeof(notif));
                notif.command = CMD_MSG;
                strncpy(notif.sender, "SERVER", 31);
                strncpy(notif.target, lista[i].username, 31);
                strncpy(notif.payload, "Tu status cambió a INACTIVE por inactividad", 956);
                notif.payload_len = (uint16_t)strlen(notif.payload);
                send(lista[i].sockfd, &notif, sizeof(notif), 0);

                printf("[MONITOR] %s → INACTIVE por inactividad\n", lista[i].username);
            }
        }
        pthread_mutex_unlock(&mutex_lista);
    }
    return NULL;
}

/* ──────────────────────────────────────────────────────────────────────
   handle_client: función que corre en un thread por cada cliente.
   Recibe paquetes en loop y los procesa según pkt.command.
   ────────────────────────────────────────────────────────────────────── */
void *handle_client(void *arg) {
    int sockfd = *(int *)arg;
    free(arg);

    ChatPacket pkt;

    while (1) {
        /* Bloquea hasta recibir exactamente 1024 bytes */
        int bytes = recv(sockfd, &pkt, sizeof(ChatPacket), MSG_WAITALL);

        /* recv() devuelve 0 (cierre limpio) o -1 (error/caída) */
        if (bytes <= 0) {
            pthread_mutex_lock(&mutex_lista);
            int idx = find_client_by_fd(sockfd);
            char username[32] = {0};
            if (idx != -1) {
                strncpy(username, lista[idx].username, 31);
                lista[idx].activo = 0;
                num_clientes--;
            }
            pthread_mutex_unlock(&mutex_lista);

            if (strlen(username) > 0) {
                ChatPacket disc;
                memset(&disc, 0, sizeof(disc));
                disc.command = CMD_DISCONNECTED;
                strncpy(disc.sender, "SERVER", 31);
                strncpy(disc.target, "ALL", 31);
                strncpy(disc.payload, username, 956);
                disc.payload_len = (uint16_t)strlen(disc.payload);
                broadcast_packet(&disc, sockfd);
                printf("[SERVER] %s se desconectó abruptamente\n", username);
            }
            close(sockfd);
            return NULL;
        }

        /* Actualiza timestamp y reactiva status si estaba INACTIVE */
        pthread_mutex_lock(&mutex_lista);
        int idx = find_client_by_fd(sockfd);
        int reactivado = 0;
        if (idx != -1) {
            lista[idx].ultimo_mensaje = time(NULL);
            if (strcmp(lista[idx].status, STATUS_INACTIVO) == 0) {
                strncpy(lista[idx].status, STATUS_ACTIVO, 15);
                reactivado = 1;  /* Fix: recordar que cambiamos el status */
            }
        }
        pthread_mutex_unlock(&mutex_lista);

        /* Fix: notifica al cliente que su status volvió a ACTIVE */
        if (reactivado) {
            ChatPacket notif_activo;
            memset(&notif_activo, 0, sizeof(notif_activo));
            notif_activo.command = CMD_MSG;
            strncpy(notif_activo.sender, "SERVER", 31);
            strncpy(notif_activo.target, pkt.sender, 31);
            strncpy(notif_activo.payload, "Tu status volvió a ACTIVE", 956);
            notif_activo.payload_len = (uint16_t)strlen(notif_activo.payload);
            send_packet(sockfd, &notif_activo);
        }

        /* ── Despacho de comandos ── */
        switch (pkt.command) {

            /* ─── REGISTER ─────────────────────────────────────────── */
            case CMD_REGISTER: {
                ChatPacket resp;
                memset(&resp, 0, sizeof(resp));
                resp.command = CMD_ERROR;
                strncpy(resp.sender, "SERVER", 31);
                strncpy(resp.target, pkt.sender, 31);

                pthread_mutex_lock(&mutex_lista);

                /* Verifica que el nombre no esté en uso */
                if (find_client_by_name(pkt.sender) != -1) {
                    pthread_mutex_unlock(&mutex_lista);
                    strncpy(resp.payload, "Usuario ya existe", 956);
                    resp.payload_len = (uint16_t)strlen(resp.payload);
                    send_packet(sockfd, &resp);
                    close(sockfd);
                    return NULL;
                }

                /* Fix: verifica que la IP no esté ya registrada */
                struct sockaddr_in addr_check;
                socklen_t addr_check_len = sizeof(addr_check);
                getpeername(sockfd, (struct sockaddr *)&addr_check, &addr_check_len);
                char ip_entrante[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &addr_check.sin_addr, ip_entrante, INET_ADDRSTRLEN);
                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (lista[i].activo && strcmp(lista[i].ip, ip_entrante) == 0) {
                        pthread_mutex_unlock(&mutex_lista);
                        strncpy(resp.payload, "IP ya conectada", 956);
                        resp.payload_len = (uint16_t)strlen(resp.payload);
                        send_packet(sockfd, &resp);
                        close(sockfd);
                        return NULL;
                    }
                }

                /* Busca un slot libre en la lista */
                int slot = -1;
                for (int i = 0; i < MAX_CLIENTS; i++) {
                    if (!lista[i].activo) { slot = i; break; }
                }
                if (slot == -1) {
                    pthread_mutex_unlock(&mutex_lista);
                    strncpy(resp.payload, "Servidor lleno", 956);
                    resp.payload_len = (uint16_t)strlen(resp.payload);
                    send_packet(sockfd, &resp);
                    close(sockfd);
                    return NULL;
                }

                /* Obtiene la IP real del cliente */
                struct sockaddr_in addr;
                socklen_t addr_len = sizeof(addr);
                getpeername(sockfd, (struct sockaddr *)&addr, &addr_len);

                /* Registra al cliente en la lista */
                strncpy(lista[slot].username, pkt.sender, 31);
                inet_ntop(AF_INET, &addr.sin_addr, lista[slot].ip, INET_ADDRSTRLEN);
                strncpy(lista[slot].status, STATUS_ACTIVO, 15);
                lista[slot].sockfd          = sockfd;
                lista[slot].activo          = 1;
                lista[slot].ultimo_mensaje  = time(NULL);
                num_clientes++;
                pthread_mutex_unlock(&mutex_lista);

                /* Responde con bienvenida */
                resp.command = CMD_OK;
                char welcome[64];
                snprintf(welcome, sizeof(welcome), "Bienvenido %s", pkt.sender);
                strncpy(resp.payload, welcome, 956);
                resp.payload_len = (uint16_t)strlen(resp.payload);
                send_packet(sockfd, &resp);

                printf("[SERVER] %s conectado desde %s\n",
                       lista[slot].username, lista[slot].ip);
                break;
            }

            /* ─── BROADCAST ─────────────────────────────────────────── */
            case CMD_BROADCAST: {
                ChatPacket msg;
                memset(&msg, 0, sizeof(msg));
                msg.command = CMD_MSG;
                strncpy(msg.sender, pkt.sender, 31);
                strncpy(msg.target, "ALL", 31);
                strncpy(msg.payload, pkt.payload, 956);
                msg.payload_len = pkt.payload_len;
                /* exclude_fd = -1 → todos reciben, incluso el emisor */
                broadcast_packet(&msg, -1);
                break;
            }

            /* ─── DIRECT ────────────────────────────────────────────── */
            case CMD_DIRECT: {
                pthread_mutex_lock(&mutex_lista);
                int target_idx = find_client_by_name(pkt.target);
                if (target_idx == -1) {
                    pthread_mutex_unlock(&mutex_lista);
                    ChatPacket err;
                    memset(&err, 0, sizeof(err));
                    err.command = CMD_ERROR;
                    strncpy(err.sender, "SERVER", 31);
                    strncpy(err.target, pkt.sender, 31);
                    strncpy(err.payload, "Destinatario no conectado", 956);
                    err.payload_len = (uint16_t)strlen(err.payload);
                    send_packet(sockfd, &err);
                    break;
                }
                int target_fd = lista[target_idx].sockfd;
                pthread_mutex_unlock(&mutex_lista);

                ChatPacket msg;
                memset(&msg, 0, sizeof(msg));
                msg.command = CMD_MSG;
                strncpy(msg.sender, pkt.sender, 31);
                strncpy(msg.target, pkt.target, 31);
                strncpy(msg.payload, pkt.payload, 956);
                msg.payload_len = pkt.payload_len;
                send_packet(target_fd, &msg);
                break;
            }

            /* ─── LIST ──────────────────────────────────────────────── */
            case CMD_LIST: {
                send_user_list(sockfd, pkt.sender);
                break;
            }

            /* ─── INFO ──────────────────────────────────────────────── */
            case CMD_INFO: {
                send_user_info(sockfd, pkt.target, pkt.sender);
                break;
            }

            /* ─── STATUS ────────────────────────────────────────────── */
            case CMD_STATUS: {
                pthread_mutex_lock(&mutex_lista);
                int idx2 = find_client_by_fd(sockfd);
                if (idx2 != -1) {
                    strncpy(lista[idx2].status, pkt.payload, 15);
                }
                pthread_mutex_unlock(&mutex_lista);

                ChatPacket resp;
                memset(&resp, 0, sizeof(resp));
                resp.command = CMD_OK;
                strncpy(resp.sender, "SERVER", 31);
                strncpy(resp.target, pkt.sender, 31);
                strncpy(resp.payload, pkt.payload, 956);
                resp.payload_len = (uint16_t)strlen(resp.payload);
                send_packet(sockfd, &resp);
                break;
            }

            /* ─── LOGOUT ────────────────────────────────────────────── */
            case CMD_LOGOUT: {
                pthread_mutex_lock(&mutex_lista);
                int idx3 = find_client_by_fd(sockfd);
                char username[32] = {0};
                if (idx3 != -1) {
                    strncpy(username, lista[idx3].username, 31);
                    lista[idx3].activo = 0;
                    num_clientes--;
                }
                pthread_mutex_unlock(&mutex_lista);

                /* Confirma al cliente que sale */
                ChatPacket resp;
                memset(&resp, 0, sizeof(resp));
                resp.command = CMD_OK;
                strncpy(resp.sender, "SERVER", 31);
                strncpy(resp.target, username, 31);
                strncpy(resp.payload, "Hasta luego", 956);
                resp.payload_len = (uint16_t)strlen(resp.payload);
                send_packet(sockfd, &resp);

                /* Notifica a los demás */
                ChatPacket disc;
                memset(&disc, 0, sizeof(disc));
                disc.command = CMD_DISCONNECTED;
                strncpy(disc.sender, "SERVER", 31);
                strncpy(disc.target, "ALL", 31);
                strncpy(disc.payload, username, 956);
                disc.payload_len = (uint16_t)strlen(disc.payload);
                broadcast_packet(&disc, sockfd);

                close(sockfd);
                printf("[SERVER] %s se desconectó\n", username);
                return NULL;
            }

        } /* fin switch */
    } /* fin while */

    return NULL;
}

/* ──────────────────────────────────────────────────────────────────────
   main: punto de entrada del servidor.
   Crea el socket, hace bind/listen y acepta conexiones en loop.
   ────────────────────────────────────────────────────────────────────── */
int main(int argc, char *argv[]) {
    if (argc != 2) {
        fprintf(stderr, "Uso: %s <puerto>\n", argv[0]);
        exit(EXIT_FAILURE);
    }

    int puerto = atoi(argv[1]);

    /* Crea socket TCP */
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) { perror("socket"); exit(EXIT_FAILURE); }

    /* Permite reusar el puerto inmediatamente tras reiniciar el servidor */
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    /* Configura dirección del servidor */
    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family      = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;   /* acepta de cualquier IP */
    server_addr.sin_port        = htons(puerto);

    if (bind(server_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        perror("bind"); exit(EXIT_FAILURE);
    }

    if (listen(server_fd, 10) < 0) {
        perror("listen"); exit(EXIT_FAILURE);
    }

    /* Fix: ignora SIGPIPE para que el servidor no muera al enviar
       a un cliente que ya se desconectó abruptamente */
    signal(SIGPIPE, SIG_IGN);

    printf("[SERVER] Escuchando en puerto %d...\n", puerto);

    /* Lanza el thread monitor de inactividad */
    pthread_t monitor_tid;
    pthread_create(&monitor_tid, NULL, inactivity_monitor, NULL);
    pthread_detach(monitor_tid);

    /* Loop principal: acepta conexiones indefinidamente */
    while (1) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);

        /* Aloja el fd en el heap para pasarlo al thread sin race condition */
        int *client_fd = malloc(sizeof(int));
        *client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_len);

        if (*client_fd < 0) {
            perror("accept");
            free(client_fd);
            continue;
        }

        /* Crea un thread para atender a este cliente */
        pthread_t tid;
        pthread_create(&tid, NULL, handle_client, client_fd);
        pthread_detach(tid); /* el thread se limpia solo al terminar */
    }

    close(server_fd);
    return 0;
}
