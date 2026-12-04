#include "message.h"

#define PARSE(json) message_parse(json, sizeof(json) - 1, &msg)

int main(int argc, char **argv, char **envp)
{
    (void)argc;
    (void)argv;
    (void)envp;
    struct Message msg;
    if (PARSE("{\"marker\":{\"revision\":1},\"revision\":18446744073709551615}") ||
        !msg.has_revision || msg.revision != ~(u64)0) return 1;
    if (PARSE("{\"revision\":18446744073709551616}") || msg.has_revision) return 2;
    if (PARSE("{\"revision\":1,\"revision\":2}") || msg.has_revision) return 3;
    if (PARSE("{\"revision\":1.5}") || msg.has_revision) return 4;
    if (PARSE("{\"type\":\"j\\u006fin\",\"request_id\":\"\\ud83d\\ude80\"}") ||
        msg.type[1] != 'o' || (u8)msg.request_id[0] != 0xf0 || msg.request_id[4]) return 5;
    if (PARSE("{\"request_id\":\"a\\n\"}") || msg.request_id[0]) return 6;
    if (PARSE("{\"type\":\"\\ud800\"}") == 0) return 7;
    if (PARSE("{\"type\":\"\xc0\x80\"}") == 0) return 8;
    if (PARSE("{\"type\":\"missing end") == 0) return 9;
    if (PARSE("{\"markers\":[{\"id\":\"revision\"}],\"revision\":0}") ||
        !msg.has_revision || msg.revision != 0) return 10;
    return 0;
}
