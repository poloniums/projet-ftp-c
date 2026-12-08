# Makefile du projet FTP (C / ncurses)
# Usage : make | make STRICT=1 | make clean | make fclean | make re
#         make valgrind PROG=./test_network ARGS="..."

CC      = gcc
CFLAGS  = -Wall -Wextra -std=c11 -D_POSIX_C_SOURCE=200809L -g -Iinclude -MMD -MP
LDFLAGS =

# make STRICT=1 : ajoute -Werror (a utiliser avant chaque jalon / rendu)
ifdef STRICT
CFLAGS += -Werror
endif

OBJ_DIR = obj

# Modules communs (pris en compte seulement s'ils existent)
COMMON_SRC = $(wildcard src/network.c src/transfer.c src/compress.c)
SERVER_SRC = $(COMMON_SRC) $(wildcard src/server.c src/server_main.c)
CLIENT_SRC = $(COMMON_SRC) $(wildcard src/client.c src/client_main.c \
                                     src/ui_ncurses.c src/anim_ncurses.c)

COMMON_OBJ = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(COMMON_SRC))
SERVER_OBJ = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(SERVER_SRC))
CLIENT_OBJ = $(patsubst src/%.c,$(OBJ_DIR)/%.o,$(CLIENT_SRC))

# Bibliotheques ajoutees automatiquement quand les modules existent
LIBS_COMMON =
ifneq ($(wildcard src/compress.c),)
LIBS_COMMON += -lz
endif
LIBS_SERVER = $(LIBS_COMMON) -lpthread
LIBS_CLIENT = $(LIBS_COMMON) -lncurses

# Executables construits (a la racine)
TARGETS = test_network test_server_client
ifneq ($(wildcard src/server_main.c),)
TARGETS += server
endif
ifneq ($(wildcard src/client_main.c),)
TARGETS += client
endif

PROG ?= ./test_network
ARGS ?=

.PHONY: all clean fclean re valgrind

all: $(TARGETS)

server: $(SERVER_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) $(LIBS_SERVER)

client: $(CLIENT_OBJ)
	$(CC) $(CFLAGS) $^ -o $@ $(LDFLAGS) $(LIBS_CLIENT)

test_network: tests/test_network.c $(COMMON_OBJ)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS)) $^ -o $@ $(LDFLAGS) $(LIBS_COMMON)

test_server_client: tests/test_server_client.c $(COMMON_OBJ)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS)) $^ -o $@ $(LDFLAGS) $(LIBS_COMMON)

$(OBJ_DIR)/%.o: src/%.c | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

valgrind: all
	valgrind --leak-check=full --show-leak-kinds=all $(PROG) $(ARGS)

clean:
	rm -rf $(OBJ_DIR)

fclean: clean
	rm -f server client test_network test_server_client

re: fclean all

-include $(wildcard $(OBJ_DIR)/*.d)
