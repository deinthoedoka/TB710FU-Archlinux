CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -Werror -fPIC -fstack-protector-strong -D_FORTIFY_SOURCE=2
LDFLAGS ?= -shared -Wl,-z,relro,-z,now
LIBS = -lpam

TARGET = pam_tb_face.so

all: $(TARGET)

$(TARGET): pam_tb_face.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $< $(LIBS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
