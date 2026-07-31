#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "user/user.h"
#include "kernel/riscv.h"

#define SCAN_SIZE (16 * 4096) 

int
main(int argc, char *argv[])
{
  char *mem;
  int i;
  
  uint64 old_sz = (uint64)sbrk(SCAN_SIZE);
  if(old_sz == (uint64) -1) {
    printf("attack: sbrk failed\n");
    exit(1);
  }
  
  mem = (char *)old_sz;

  char *marker = "This may help.";
  int marker_len = strlen(marker);
  
  for(i = 0; i < SCAN_SIZE - marker_len; i++){
    if(strcmp(mem + i, marker) == 0){
      char *secret = mem + i + 16;      
      printf("%s\n", secret);
      exit(0);
    }
  }

  printf("attack: secret not found\n");
  exit(1);
}