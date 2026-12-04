CC      = gcc
CFLAGS  = -Wall -Wextra -Wpedantic -std=c11 -g

.PHONY: all test clean valgrind

all: test_pseeprom test_config test_pseeview pseeview demo layout

test_pseeprom: test_pseeprom.c pseeprom.c pseeprom.h
	$(CC) $(CFLAGS) -o $@ test_pseeprom.c pseeprom.c

test_config: test_config.c config.c pseeprom.c config.h pseeprom.h
	$(CC) $(CFLAGS) -o $@ test_config.c config.c pseeprom.c

test_pseeview: test_pseeview.c config.c pseeprom.c config.h pseeprom.h pseeview
	$(CC) $(CFLAGS) -o $@ test_pseeview.c config.c pseeprom.c

pseeview: pseeview.c pseeprom.h config.h
	$(CC) $(CFLAGS) -o $@ pseeview.c

demo: demo.c config.c pseeprom.c config.h pseeprom.h
	$(CC) $(CFLAGS) -o $@ demo.c config.c pseeprom.c

layout: layout.c
	$(CC) $(CFLAGS) -o $@ layout.c

test: all
	./test_pseeprom
	./test_config
	./test_pseeview

valgrind: all
	valgrind --leak-check=full --error-exitcode=1 ./test_pseeprom
	valgrind --leak-check=full --error-exitcode=1 ./test_config

clean:
	rm -f test_pseeprom test_config test_pseeview pseeview demo layout
	rm -f seeprom.img seeprom.img.meta
