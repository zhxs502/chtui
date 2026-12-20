#define DIGEST_IMPLEMENTATION
#include "digest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc,char**argv){
	FILE*f=fopen(argv[1],"rb");fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);
	unsigned char*b=malloc(n?n:1);fread(b,1,n,f);fclose(f);
	uint32_t h256[8];uint64_t h512[8];int i;
	digest_sha256(b,(uint32_t)n,h256);
	digest_sha512(b,(uint64_t)n,h512);
	for(i=0;i<8;i++)printf("%08x",h256[i]);printf(" ");
	for(i=0;i<8;i++)printf("%016lx",h512[i]);printf("\n");
	return 0;
}
