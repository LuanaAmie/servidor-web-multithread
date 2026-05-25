CC=gcc
CFLAGS=-Wall -Wextra -pthread
TARGET=servidor
SRC=servidor_web_multithread.c

all:
	$(CC) $(CFLAGS) $(SRC) -o $(TARGET)

run: all
	./$(TARGET) 8080 4 ./www

clean:
	rm -f $(TARGET) access.log
