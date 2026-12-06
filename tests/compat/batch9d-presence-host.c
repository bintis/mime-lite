/* Native lifecycle test of the Linux presence implementation: same-process windows, races and shutdown. */
#define _GNU_SOURCE
#include "../../host/linux/presence.c"
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>

void mime_log(MimeLogLevel level, const char *format, ...) { (void)level; (void)format; }
size_t mime_utf16_to_utf8(char *dst, size_t capacity, const uint16_t *src, size_t count)
{
    size_t i=0;for(;i<count&&i+1<capacity;i++)dst[i]=(char)src[i];dst[i]=0;return i;
}
static const uint16_t image[]={'C',':','\\','B','a','t','c','h','9','\\','p','r','e','s','e','n','c','e','.','e','x','e',0};
static void *churn(void *argument)
{
    uint32_t base=(uint32_t)(uintptr_t)argument;
    for(unsigned i=0;i<100;i++) {
        mime_presence_window(base,base,image,22);
        mime_presence_window(base+1,base,image,22);
        mime_presence_window_gone(base);
        mime_presence_process_gone(base);
    }
    return nullptr;
}
int main(int argc,char **argv)
{
    int helper=mime_ui_presence_helper(argc,argv);if(helper>=0)return helper;
    mime_presence_window(1,1,image,22);
    pthread_mutex_lock(&g_lock);pid_t child=find_shadow(1)->host;pthread_mutex_unlock(&g_lock);
    assert(child>0&&kill(child,0)==0);
    mime_presence_window(2,1,image,22);mime_presence_window_gone(1);
    assert(kill(child,0)==0); /* another window still owns this presence */
    mime_presence_window_gone(2);
    for(unsigned i=0;i<100&&kill(child,0)==0;i++)usleep(1000);
    assert(kill(child,0)<0&&errno==ESRCH);
    /* Never consume a child belonging to a different host subsystem. */
    pid_t unrelated=fork();assert(unrelated>=0);if(!unrelated)_exit(37);
    pthread_t workers[4];for(unsigned i=0;i<4;i++)assert(!pthread_create(&workers[i],0,churn,(void*)(uintptr_t)(10+i*2)));
    for(unsigned i=0;i<4;i++)pthread_join(workers[i],0);
    mime_presence_window(100,100,image,22); /* live helper must be terminated by shutdown */
    mime_presence_shutdown();
    int status;assert(waitpid(unrelated,&status,0)==unrelated&&WIFEXITED(status)&&WEXITSTATUS(status)==37);
    assert(waitpid(-1,&status,WNOHANG)==-1&&errno==ECHILD);
    /* Late VM notifications after shutdown cannot create another helper. */
    mime_presence_window(101,101,image,22);
    assert(waitpid(-1,&status,WNOHANG)==-1&&errno==ECHILD);
    puts("BATCH9D PRESENCE HOST LIFECYCLE PASS: 400 churn rounds, exact-child reaping, shutdown drained");
    return 0;
}
