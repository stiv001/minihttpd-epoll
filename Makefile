CC      ?= gcc
CFLAGS  ?= -O2 -g
override CFLAGS += -std=c11 -Wall -Wextra -Iinclude -MMD -MP
SRC     = $(wildcard src/*.c)
OBJ     = $(SRC:src/%.c=build/%.o)
TARGET  = minihttpd

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^

build/%.o: src/%.c | build
	$(CC) $(CFLAGS) -c $< -o $@

build:
	mkdir -p build

test: $(TARGET)
	python3 tests/test_minihttpd.py

# lo mismo, pero deteniendose ante errores de memoria o de C indefinido
test-memoria:
	$(MAKE) clean
	$(MAKE) test CFLAGS="-g -O1 -Werror -fsanitize=address,undefined -fno-sanitize-recover=all"
	$(MAKE) clean

clean:
	rm -rf build $(TARGET)

-include $(OBJ:.o=.d)

.PHONY: all test test-memoria clean
