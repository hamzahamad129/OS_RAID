CC      = gcc
CFLAGS  = -Wall -Wextra -O2 -std=c11 -D_GNU_SOURCE
SRC     = src/main.c src/raid.c src/disk.c
OBJ     = $(SRC:.c=.o)

raid: $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ)

src/%.o: src/%.c src/raid.h
	$(CC) $(CFLAGS) -c $< -o $@

test: raid
	bash tests/test.sh

demo: raid
	bash tests/demo.sh

clean:
	rm -f raid $(OBJ)
	rm -rf raid_disks

.PHONY: test demo clean
