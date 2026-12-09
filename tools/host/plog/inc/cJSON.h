#pragma once
typedef struct cJSON { struct cJSON *next, *child; char *string; char *valuestring; double valuedouble; int type; } cJSON;
cJSON *cJSON_CreateObject(void); void cJSON_Delete(cJSON*);
cJSON *cJSON_AddStringToObject(cJSON*,const char*,const char*); cJSON *cJSON_AddNumberToObject(cJSON*,const char*,double);
cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON*,const char*);
