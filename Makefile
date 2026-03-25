# Makefile — ProyectoSistosChat
# Compila servidor y cliente por separado

CC      = gcc
CFLAGS  = -Wall -Wextra -pthread
SRCDIR  = src

# Compila ambos ejecutables por defecto
all: servidor cliente

# Compila el servidor
servidor: $(SRCDIR)/servidor.c $(SRCDIR)/protocolo.h
	$(CC) $(CFLAGS) -o servidor $(SRCDIR)/servidor.c

# Compila el cliente
cliente: $(SRCDIR)/cliente.c $(SRCDIR)/protocolo.h
	$(CC) $(CFLAGS) -o cliente $(SRCDIR)/cliente.c

# Elimina los ejecutables
clean:
	rm -f servidor cliente

.PHONY: all clean
