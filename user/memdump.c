#include "kernel/types.h"
#include "user/user.h"
#include "kernel/fcntl.h"

void memdump(char *fmt, char *data);

int
main(int argc, char *argv[])
{
  if(argc == 1){
    printf("Example 1:\n");
    int a[2] = { 61810, 2025 };
    memdump("ii", (char*) a);
    
    printf("Example 2:\n");
    memdump("S", "a string");
    
    printf("Example 3:\n");
    char *s = "another";
    memdump("s", (char *) &s);

    struct sss {
      char *ptr;
      int num1;
      short num2;
      char byte;
      char bytes[8];
    } example;
    
    example.ptr = "hello";
    example.num1 = 1819438967;
    example.num2 = 100;
    example.byte = 'z';
    strcpy(example.bytes, "xyzzy");
    
    printf("Example 4:\n");
    memdump("pihcS", (char*) &example);
    
    printf("Example 5:\n");
    memdump("sccccc", (char*) &example);
  } else if(argc == 2){
    // format in argv[1], up to 512 bytes of data from standard input.
    char data[512];
    int n = 0;
    memset(data, '\0', sizeof(data));
    while(n < sizeof(data)){
      int nn = read(0, data + n, sizeof(data) - n);
      if(nn <= 0)
        break;
      n += nn;
    }
    memdump(argv[1], data);
  } else {
    printf("Usage: memdump [format]\n");
    exit(1);
  }
  exit(0);
}

void
memdump(char *fmt, char *data)
{
  int i = 0;
  while(*fmt){
    char c = *fmt++;
    switch(c){
      case 'i':
        printf("%d\n", *(int*) (data + i));
        i += sizeof(int);
        break;
      case 'h':
        printf("%d\n", *(short*) (data + i));
        i += sizeof(short);
        break;
      case 'c':
        printf("%c\n", *(char*) (data + i));
        i += sizeof(char);
        break;
      case 'p':
        printf("%x\n", *(uint32*) (data + i));
        i += sizeof(void*);
        break;
      case 's':
        printf("%s\n", *(char**) (data + i));
        i += sizeof(char*);
        break;
      case 'S':
        printf("%s\n", data + i);
        while(*(data + i) != '\0')
          i++;
        i++; // skip null terminator
        break;
      default:
        printf("Unknown format character: %c\n", c);
    }
  }
}
