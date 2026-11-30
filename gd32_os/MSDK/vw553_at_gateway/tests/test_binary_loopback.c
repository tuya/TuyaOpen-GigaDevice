#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct { const char *data; uint32_t size; } at_hw_send_fragment_t;
#define sys_malloc malloc
#define sys_mfree free
static uint8_t input[4096], output[4300];
static uint8_t *armed;
static size_t armed_size, output_size;
static int fail_receive, arm_calls;
static int gateway_spi_transport_arm_rx(uint8_t *p, size_t n)
{ assert(n <= sizeof(input)); armed=p; armed_size=n; ++arm_calls; return 0; }
static int gateway_spi_transport_wait_rx(uint32_t ms)
{ assert(ms>=1000 && ms<=120000 && armed); memcpy(armed,input,armed_size); return fail_receive ? -1 : 0; }
static void at_hw_send(char *p, int n)
{
 if (n==1 && p[0]=='>') { assert(armed); return; }
 assert(output_size+(size_t)n<=sizeof(output)); memcpy(output+output_size,p,n); output_size+=n;
}
static void at_hw_send_frame(const at_hw_send_fragment_t *f, uint32_t n)
{ for (uint32_t i=0;i<n;++i) at_hw_send((char *)f[i].data,(int)f[i].size); }
#include "../diagnostics/binary_loopback.inc"
int main(void)
{
 assert(loop_crc32((const uint8_t *)"123456789",9)==0xcbf43926U);
 const size_t sizes[]={1,239,240,241,1024,4096};
 for (size_t k=0;k<sizeof(sizes)/sizeof(sizes[0]);++k) {
  char size[20], seq[]="65535", cmd[]="AT+TY553XLOOP";
  snprintf(size,sizeof(size),"%u",(unsigned)sizes[k]);
  for (size_t j=0;j<sizes[k];++j) input[j]=(uint8_t)j;
  char *argv[]={cmd,size,seq}; output_size=0; armed=NULL;
  at_binary_loopback(3,argv);
  char *body=strstr((char *)output,"\r\n"); assert(body); body+=2;
  assert(output_size==(size_t)(body-(char *)output)+sizes[k]+6);
  assert(!memcmp(body,input,sizes[k])); assert(!memcmp(body+sizes[k],"\r\nOK\r\n",6));
 }
 const char *invalid[]={"0","4097","-1","+1","1x","9999999999999999999999999"};
 for (size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i) {
  char *argv[]={"AT+TY553XLOOP",(char *)invalid[i],"1"};
  output_size=0; arm_calls=0; at_binary_loopback(3,argv);
  assert(arm_calls==0 && output_size==7 && !memcmp(output,"ERROR\r\n",7));
 }
 char *manual[]={"AT+TY553XLOOP","241","7","120000"};
 output_size=0; at_binary_loopback(4,manual); assert(output_size>241);
 char *bad_timeout[]={"AT+TY553XLOOP","241","7","120001"};
 output_size=0; arm_calls=0; at_binary_loopback(4,bad_timeout);
 assert(arm_calls==0 && output_size==7);
 char *argv[]={"AT+TY553XLOOP","241","7"};
 fail_receive=1; output_size=0; at_binary_loopback(3,argv);
 assert(output_size==7 && !memcmp(output,"ERROR\r\n",7));
 puts("binary diagnostic handler checks passed");
}
