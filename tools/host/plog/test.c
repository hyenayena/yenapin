#include <string.h>
#include <assert.h>
#include "stubs.h"
#include "cJSON.h"
#include "store.h"
#include "plog.h"
static uint8_t flash[0x100000];
static esp_partition_t P; void *esp_flash_default_chip;
static esp_reset_reason_t reason = ESP_RST_POWERON;
esp_reset_reason_t esp_reset_reason(void){return reason;}
esp_err_t esp_flash_get_size(void*c,uint32_t*s){*s=32<<20;return 0;}
esp_err_t esp_partition_register_external(void*c,size_t o,size_t n,const char*l,esp_partition_type_t t,esp_partition_subtype_t st,const esp_partition_t**p){*p=&P;return 0;}
esp_err_t esp_partition_read(const esp_partition_t*p,size_t o,void*d,size_t n){memcpy(d,flash+o,n);return 0;}
esp_err_t esp_partition_write(const esp_partition_t*p,size_t o,const void*d,size_t n){for(size_t i=0;i<n;i++)flash[o+i]&=((uint8_t*)d)[i];return 0;}
esp_err_t esp_partition_erase_range(const esp_partition_t*p,size_t o,size_t n){assert(o%4096==0&&n==4096);memset(flash+o,0xff,n);return 0;}
static int32_t kv_sent, kv_boot;
int32_t store_get_i32(const char*k,int32_t d){return !strcmp(k,"plogsent")?kv_sent:kv_boot;}
void store_set_i32(const char*k,int32_t v){if(!strcmp(k,"plogsent"))kv_sent=v;else kv_boot=v;}
static vprintf_like_t hk;
static int quiet(const char*f,va_list a){return 0;}
vprintf_like_t esp_log_set_vprintf(vprintf_like_t f){hk=f;return quiet;}
static void vcall(const char*fmt,...){va_list a;va_start(a,fmt);hk(fmt,a);va_end(a);}
void esp_log_line(char l,const char*t,const char*fmt,...){ if(!hk) return; char b[300]; va_list a; va_start(a,fmt); vsnprintf(b,sizeof b,fmt,a); va_end(a); vcall("\033[0;32m%c (1) %s: %s\033[0m\r\n",l,t,b);}
/* mini cJSON */
cJSON *cJSON_CreateObject(void){return calloc(1,sizeof(cJSON));}
static cJSON*add(cJSON*o,const char*k){cJSON*c=calloc(1,sizeof(cJSON));c->string=strdup(k);c->next=o->child;o->child=c;return c;}
cJSON *cJSON_AddStringToObject(cJSON*o,const char*k,const char*v){cJSON*c=add(o,k);c->valuestring=strdup(v);return c;}
cJSON *cJSON_AddNumberToObject(cJSON*o,const char*k,double v){cJSON*c=add(o,k);c->valuedouble=v;return c;}
cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON*o,const char*k){for(cJSON*c=o->child;c;c=c->next)if(!strcmp(c->string,k))return c;return NULL;}
void cJSON_Delete(cJSON*o){cJSON*c=o->child;while(c){cJSON*n=c->next;free(c->string);free(c->valuestring);free(c);c=n;}free(o);}
static double num(cJSON*j,const char*k){return cJSON_GetObjectItemCaseSensitive(j,k)->valuedouble;}
static void lines(int n){for(int i=0;i<n;i++)ESP_LOGI("t","line %d with some padding text to fill the buffer up",i);}
static int drain(void){ uint32_t upto=plog_cut(); int got=0; cJSON*p; while((p=plog_part(upto))){ int n=num(p,"n"); got+=n; assert(num(p,"left")>=0); const char*x=cJSON_GetObjectItemCaseSensitive(p,"x")->valuestring; assert(!strchr(x,'\033')&&!strchr(x,'\r')); plog_ack(num(p,"id")); cJSON_Delete(p);} return got;}
static void flushes(void){ /* the writer task, run by hand */ plog_flush(); }
int main(void){
  memset(flash,0xff,sizeof flash);
  plog_init();                          /* logs its own start line */
  assert(plog_count()==1);
  lines(10); assert(plog_count()==11);
  assert(drain()==11); assert(plog_count()==0); assert(kv_sent==1);
  /* reboot: nothing lost, nothing resent */
  reason=ESP_RST_SW; plog_init(); assert(plog_count()==1); assert(drain()==1);
  /* a crash keeps the memory buffer: it reaches flash under the old start */
  lines(5); reason=ESP_RST_PANIC; plog_init(); assert(plog_count()==6);
  uint32_t upto=plog_cut(); cJSON*p=plog_part(upto); assert(num(p,"boot")==2 && num(p,"n")==5 && num(p,"left")==1); cJSON_Delete(p);
  assert(drain()==6);
  /* power loss drops only the memory buffer */
  lines(3); reason=ESP_RST_POWERON; plog_init(); assert(plog_count()==1); drain();
  /* fill: wrap around 256 parts, the overwritten ones leave the count */
  assert(!plog_full());
  for(int i=0;i<400;i++){ lines(30); flushes(); }
  assert(plog_full());
  int c=plog_count(); assert(c<=256*30+1 && c>=255*30);
  int got=drain(); assert(got==c); assert(plog_count()==0); assert(!plog_full());
  /* overflow of the memory buffer: dropped bytes are reported */
  lines(200); flushes(); upto=plog_cut(); p=plog_part(upto);
  assert(strstr(cJSON_GetObjectItemCaseSensitive(p,"x")->valuestring,"bytes dropped")); cJSON_Delete(p); drain();
  /* a part cut short (no header) is skipped */
  lines(4); flushes(); lines(4); flushes(); upto=plog_cut();
  p=plog_part(upto); uint32_t id=num(p,"id"); cJSON_Delete(p);
  memset(flash+(id%256)*4096,0xff,16);
  reason=ESP_RST_SW; plog_init(); assert(plog_count()==5); assert(drain()==5);
  /* a line longer than the hook's buffer is cut but keeps its newline */
  drain(); char lng[250]; memset(lng,'z',sizeof lng-1); lng[sizeof lng-1]=0; ESP_LOGI("t","%s",lng); ESP_LOGI("t","after");
  upto=plog_cut(); p=plog_part(upto); assert(num(p,"n")==2);
  { const char*x=cJSON_GetObjectItemCaseSensitive(p,"x")->valuestring; const char*nl=strchr(x,'\n'); assert(nl&&!strncmp(nl+1,"I (1) t: after\n",15)); }
  cJSON_Delete(p); drain();
  puts("plog: all ok"); return 0; }
