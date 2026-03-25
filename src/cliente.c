/*
 * cliente.c
 * Cliente de chat — Sistemas Operativos UVG 2026
 * Uso: ./cliente <username> <IP_servidor> <puerto>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include "protocolo.h"

/* ── Variables globales del cliente ── */
int  sockfd;             /* descriptor del socket hacia el servidor  */
char my_username[32];    /* nombre de usuario del cliente            */
char my_status[16];      /* status actual: ACTIVE / BUSY / INACTIVE  */
volatile int connected = 1; /* flag: 1 = conectado, 0 = desconectado   */

/* ── Prototipos ── */
void  send_packet     (ChatPacket *pkt);
void  print_help      (void);
void *receive_thread  (void *arg);

/* ──────────────────────────────────────────
   send_packet: envía el ChatPacket al servidor
   ────────────────────────────────────────── */
void send_packet(ChatPacket *pkt) {
    send(sockfd, pkt, sizeof(ChatPacket), 0);
}

/* ──────────────────────────────────────────
   print_help: muestra los comandos disponibles
   ────────────────────────────────────────── */
void print_help(void) {
    printf("\n╔══════════════════════════════════════════════════╗\n");
    printf("║              COMANDOS DISPONIBLES                ║\n");
    printf("╠══════════════════════════════════════════════════╣\n");
    printf("║ /broadcast <mensaje>               → Chat general║\n");
    printf("║ /msg <usuario> <mensaje>            → Privado    ║\n");
    printf("║ /status <ACTIVE|BUSY|INACTIVE>      → Cambiar    ║\n");
    printf("║ /list                               → Listar     ║\n");
    printf("║ /info <usuario>                     → Info       ║\n");
    printf("║ /help                               → Esta ayuda ║\n");
    printf("║ /exit                               → Salir      ║\n");
    printf("╚══════════════════════════════════════════════════╝\n\n");
}

/* ──────────────────────────────────────────────────────────────────────
   receive_thread: corre en un thread separado.
   Escucha mensajes del servidor y los imprime según su tipo.
   ────────────────────────────────────────────────────────────────────── */
void *receive_thread(void *arg) {
    (void)arg;
    ChatPacket pkt;

    while (connected) {
        /* Bloquea hasta recibir exactamente 1024 bytes */
        int bytes = recv(sockfd, &pkt, sizeof(ChatPacket), MSG_WAITALL);

        /* Si recv devuelve <= 0, el servidor cerró la conexión */
        if (bytes <= 0) {
            /* Fix: solo imprime error si NO fue un /exit limpio */
            if (connected) {
                printf("\n[!] Conexión con el servidor perdida.\n");
                connected = 0;
            }
            break;
        }

        /* Procesa el paquete según su comando */
        switch (pkt.command) {

            /* ─── OK: confirmación del servidor ─────────────── */
            case CMD_OK:
                /* Si el payload es un status, actualiza el estado local */
                if (strcmp(pkt.payload, STATUS_ACTIVO)   == 0 ||
                    strcmp(pkt.payload, STATUS_OCUPADO)  == 0 ||
                    strcmp(pkt.payload, STATUS_INACTIVO) == 0) {
                    strncpy(my_status, pkt.payload, 15);
                    printf("\n[STATUS] Tu estado ahora es: %s\n", my_status);
                } else {
                    printf("\n[OK] %s\n", pkt.payload);
                }
                break;

            /* ─── ERROR: mensaje de error del servidor ───────── */
            case CMD_ERROR:
                printf("\n[ERROR] %s\n", pkt.payload);
                break;

            /* ─── MSG: mensaje de chat (broadcast o privado) ─── */
            case CMD_MSG:
                /* Mensaje del propio servidor (ej: cambio de status) */
                if (strcmp(pkt.sender, "SERVER") == 0) {
                    /* Si el servidor nos puso en INACTIVE, actualizamos */
                    if (strstr(pkt.payload, "INACTIVE") != NULL) {
                        strncpy(my_status, STATUS_INACTIVO, 15);
                    }
                    printf("\n[SERVER] %s\n", pkt.payload);
                }
                /* Mensaje de broadcast: va a "ALL" */
                else if (strcmp(pkt.target, "ALL") == 0) {
                    printf("\n[GENERAL] %s: %s\n", pkt.sender, pkt.payload);
                }
                /* Mensaje directo/privado */
                else {
                    printf("\n[PRIVADO] %s → %s: %s\n",
                           pkt.sender, pkt.target, pkt.payload);
                }
                break;

            /* ─── USER_LIST: lista de usuarios conectados ──────── */
            case CMD_USER_LIST: {
                printf("\n╔══════════════════════════════════╗\n");
                printf("║       USUARIOS CONECTADOS        ║\n");
                printf("╠══════════════════════════════════╣\n");
                /* El payload viene como "alice,ACTIVE;bob,BUSY;" */
                /* strtok divide por ";" para obtener cada entrada */
                char copy[957];
                strncpy(copy, pkt.payload, 956);
                char *token = strtok(copy, ";");
                while (token != NULL) {
                    printf("║  %-32s║\n", token);
                    token = strtok(NULL, ";");
                }
                printf("╚══════════════════════════════════╝\n\n");
                break;
            }

            /* ─── USER_INFO: info de un usuario específico ───── */
            case CMD_USER_INFO:
                printf("\n[INFO] IP,Status: %s\n\n", pkt.payload);
                break;

            /* ─── DISCONNECTED: alguien se desconectó ────────── */
            case CMD_DISCONNECTED:
                printf("\n[!] %s se desconectó del chat.\n", pkt.payload);
                break;
        }

        /* Imprime el prompt de nuevo para que el usuario no se confunda */
        printf("[%s][%s]> ", my_username, my_status);
        fflush(stdout);
    }
    return NULL;
}

/* ──────────────────────────────────────────────────────────────────────
   main: punto de entrada del cliente.
   Conecta al servidor, se registra, lanza thread de recepción
   y luego procesa la entrada del usuario en un loop.
   ────────────────────────────────────────────────────────────────────── */
int main(int argc, char *argv[]) {
    if (argc != 4) {
        fprintf(stderr, "Uso: %s <username> <IP_servidor> <puerto>\n", argv[0]);
        exit(EXIT_FAILURE);
    }

    strncpy(my_username, argv[1], 31);
    char *server_ip = argv[2];
    int   puerto    = atoi(argv[3]);
    strncpy(my_status, STATUS_ACTIVO, 15);

    /* Crea socket TCP */
    sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) { perror("socket"); exit(EXIT_FAILURE); }

    /* Configura la dirección del servidor */
    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port   = htons(puerto);

    /* Convierte la IP de texto a binario */
    if (inet_pton(AF_INET, server_ip, &server_addr.sin_addr) <= 0) {
        perror("inet_pton — IP inválida");
        exit(EXIT_FAILURE);
    }

    /* Conecta al servidor */
    if (connect(sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        perror("connect");
        exit(EXIT_FAILURE);
    }

    /* ── Envía CMD_REGISTER ── */
    ChatPacket reg;
    memset(&reg, 0, sizeof(reg));
    reg.command = CMD_REGISTER;
    strncpy(reg.sender,  my_username, 31);
    strncpy(reg.payload, my_username, 956);
    reg.payload_len = (uint16_t)strlen(reg.payload);
    send_packet(&reg);

    /* Espera respuesta de registro antes de continuar */
    ChatPacket resp;
    recv(sockfd, &resp, sizeof(ChatPacket), MSG_WAITALL);
    if (resp.command == CMD_ERROR) {
        printf("[ERROR] %s\n", resp.payload);
        close(sockfd);
        exit(EXIT_FAILURE);
    }
    printf("[OK] %s\n", resp.payload);
    printf("Conectado al chat. Escribe /help para ver los comandos.\n\n");

    /* Lanza el thread que recibe mensajes del servidor */
    pthread_t recv_tid;
    pthread_create(&recv_tid, NULL, receive_thread, NULL);
    pthread_detach(recv_tid);

    /* ── Loop principal: lee comandos del usuario ── */
    char input[1024];
    ChatPacket pkt;
    while (connected) {
        printf("[%s][%s]> ", my_username, my_status);
        fflush(stdout);

        /* Lee una línea de stdin */
        if (fgets(input, sizeof(input), stdin) == NULL) break;

        /* Elimina el salto de línea al final */
        input[strcspn(input, "\n")] = 0;

        /* Ignora líneas vacías */
        if (strlen(input) == 0) continue;

        /* Prepara un paquete base limpio */
        memset(&pkt, 0, sizeof(pkt));
        strncpy(pkt.sender, my_username, 31);

        /* ── /broadcast <mensaje> ── */
        if (strncmp(input, "/broadcast ", 11) == 0) {
            pkt.command = CMD_BROADCAST;
            strncpy(pkt.payload, input + 11, 956);
            pkt.payload_len = (uint16_t)strlen(pkt.payload);
            send_packet(&pkt);

        /* ── /msg <usuario> <mensaje> ── */
        } else if (strncmp(input, "/msg ", 5) == 0) {
            char *rest  = input + 5;            /* apunta a "usuario mensaje" */
            char *space = strchr(rest, ' ');    /* busca el espacio separador */
            if (space == NULL) {
                printf("[ERROR] Uso: /msg <usuario> <mensaje>\n");
                continue;
            }
            *space = '\0';                      /* parte la cadena en dos     */
            strncpy(pkt.target,  rest,    31);  /* usuario destino             */
            strncpy(pkt.payload, space+1, 956); /* mensaje                    */
            pkt.command     = CMD_DIRECT;
            pkt.payload_len = (uint16_t)strlen(pkt.payload);
            send_packet(&pkt);

        /* ── /status <ACTIVE|BUSY|INACTIVE> ── */
        } else if (strncmp(input, "/status ", 8) == 0) {
            char *s = input + 8;
            if (strcmp(s, "ACTIVE")   != 0 &&
                strcmp(s, "BUSY")     != 0 &&
                strcmp(s, "INACTIVE") != 0) {
                printf("[ERROR] Status válidos: ACTIVE, BUSY, INACTIVE\n");
                continue;
            }
            pkt.command = CMD_STATUS;
            strncpy(pkt.payload, s, 956);
            pkt.payload_len = (uint16_t)strlen(pkt.payload);
            send_packet(&pkt);

        /* ── /list ── */
        } else if (strcmp(input, "/list") == 0) {
            pkt.command = CMD_LIST;
            send_packet(&pkt);

        /* ── /info <usuario> ── */
        } else if (strncmp(input, "/info ", 6) == 0) {
            pkt.command = CMD_INFO;
            strncpy(pkt.target, input + 6, 31);
            send_packet(&pkt);

        /* ── /help ── */
        } else if (strcmp(input, "/help") == 0) {
            print_help();

        /* ── /exit ── */
        } else if (strcmp(input, "/exit") == 0) {
            pkt.command = CMD_LOGOUT;
            /* Fix: ponemos connected=0 ANTES de enviar para que
               receive_thread no imprima "Conexión perdida" cuando
               el servidor cierre el socket tras el CMD_OK.
               receive_thread imprimirá el CMD_OK "Hasta luego". */
            connected = 0;
            send_packet(&pkt);
            sleep(1); /* da tiempo a receive_thread de imprimir el CMD_OK */

        } else {
            printf("[ERROR] Comando no reconocido. Escribe /help para ver los comandos.\n");
        }
    }

    close(sockfd);
    printf("Conexión cerrada. ¡Hasta luego!\n");
    return 0;
}
