/* check digest.h on a buffer with no trailing newline / with embedded NULs, and streaming part sizes */
#define SHA_TYPES_DEFINED
#include <stdint.h>
#define DIGEST_IMPLEMENTATION
#include "digest.h"
#include <stdio.h>
#include <string.h>
int main(void){
	uint8_t buf[4096]; int i;
	for(i=0;i<4096;i++)buf[i]=(uint8_t)(i*37+11);
	for(int n=0;n<=4096;n+=257){
		uint32_t h[8];
		digest_sha256(buf,n,h);
		for(i=0;i<8;i++)printf("%08x",h[i]);
		printf(" %d\n",n);
	}
	return 0;
}
