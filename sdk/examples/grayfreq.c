/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Temporal-only four-shade test. Same shade always has the same phase.
 * -r HZ|-p US, -d LIGHT_PERCENT, -s 0|1, -t SECS, -a sweep, -w full writes.
 */
#include "nnnix.h"
#include "nngray.h"
#include "../../arch/nuc140/regs.h"

struct setting { unsigned period,duty,scan; };
struct timing { uint32_t start,cycles,late,worst,txmax,restarts; };
static const unsigned rates[]={40,60,80,100,120,140,160};

static unsigned next_rate(unsigned period)
{
    for (unsigned i=0;i<7;++i) if (1000000u/rates[i]<period) return i;
    return 0;
}

static uint32_t micros(void)
{
    uint32_t a,b,ticks;
    do { a=sys_uptime();ticks=SYST_CVR;b=sys_uptime(); } while (a!=b);
    unsigned period=SYST_RVR+1;
    return a*1000u+(period-1u-ticks)*1000u/period;
}

static uint32_t until(uint32_t deadline)
{
    for (;;) {
        uint32_t now=micros();int32_t left=(int32_t)(deadline-now);
        if (left<=0) return now;
        if (left>1500) sys_sleep((unsigned)(left-500)/1000u);
    }
}

static void late(struct timing *s,uint32_t at,uint32_t due)
{
    int32_t d=(int32_t)(at-due);
    if (d>100) ++s->late;
    if (d>0 && (uint32_t)d>s->worst) s->worst=(uint32_t)d;
}

static void text(uint8_t *p,int x,int y,const char *s)
{
    for (;*s;++s,x+=4) {
        unsigned c=(unsigned char)*s;if (c<32 || c>127) c='?';
        unsigned glyph=__nn_lib->font3x5[c-32];
        for (unsigned dx=0;dx<3;++dx) for (unsigned dy=0;dy<5;++dy)
            if ((glyph>>(5*dx+dy))&1u) nngray_put(p,x+(int)dx,y+(int)dy,3);
    }
}

static void scene(uint8_t *p,const struct setting *c)
{
    memset(p,0,NNGRAY_BYTES);
    for (int y=17;y<64;++y) for (int x=0;x<128;++x)
        nngray_put(p,x,y,(unsigned)x/32u);
    char line[33];unsigned mhz=1000000000u/c->period;
    snprintf(line,sizeof line,"%u.%03uHZ S%u %u/%u%%",mhz/1000,mhz%1000,c->scan,c->duty,100-c->duty);
    text(p,0,0,line);
    text(p,0,7,"1..7:HZ F:SCAN A/D Q/E:US");
    for (unsigned i=0;i<4;++i) { char label[2]={(char)('0'+i),0};text(p,(int)(15+32*i),11,label); }
}

static int valid(const struct setting *c,unsigned minimum)
{
    if (c->period<1000 || c->period>100000 || !c->duty || c->duty>49 || c->scan>1) return 0;
    unsigned first=c->period*c->duty/100u;
    return first>=minimum && c->period-first>=minimum;
}

static int send(int lcd,const uint8_t *plane,const struct nngray_run *runs,unsigned n)
{
    for (unsigned i=0;i<n;++i) {
        int r=sys_lseek(lcd,runs[i].offset,SEEK_SET);
        if (r<0) return r;
        r=sys_write(lcd,plane+runs[i].offset,runs[i].length);
        if (r!=(int)runs[i].length) return r<0 ? r : SYS_EIO;
    }
    return 0;
}

static void report(const struct timing *s)
{
    printf("grayfreq: %u cycles/%u ms, late>100us %u max %u us, txmax %u us, restart %u\n",
           s->cycles,sys_uptime()-s->start,s->late,s->worst,s->txmax,s->restarts);
}

static int number(const char *s,unsigned max,unsigned *out)
{
    unsigned n=0;if (!*s) return 0;
    for (;*s;++s) {
        if (*s<'0' || *s>'9') return 0;
        n=n*10u+(unsigned)(*s-'0');if (n>max) return 0;
    }
    *out=n;return 1;
}

int main(int argc,char **argv)
{
    struct setting c={8333,44,1};
    unsigned seconds=0,index=4;int automatic=0,whole=0;
    for (int i=1;i<argc;++i) {
        unsigned *v,max,rate=0;
        if (!strcmp(argv[i],"-a")) { automatic=1;continue; }
        if (!strcmp(argv[i],"-w")) { whole=1;continue; }
        if (!strcmp(argv[i],"-r")) { v=&rate;max=1000; }
        else if (!strcmp(argv[i],"-p")) { v=&c.period;max=100000; }
        else if (!strcmp(argv[i],"-d")) { v=&c.duty;max=49; }
        else if (!strcmp(argv[i],"-s")) { v=&c.scan;max=1; }
        else if (!strcmp(argv[i],"-t")) { v=&seconds;max=3600; }
        else goto usage;
        if (++i==argc || !number(argv[i],max,v)) goto usage;
        if (v==&rate) { if (rate<10) goto usage;c.period=1000000u/rate; }
    }
    if (automatic) { index=0;c.period=1000000u/rates[0]; }
    if (!valid(&c,0)) goto usage;
    uint8_t *planes=malloc(NNGRAY_BYTES);
    struct nngray_run runs[8];
    int lcd=-1,input=-1,e=SYS_ENOMEM;
    if (!planes) goto done;
    scene(planes,&c);
    unsigned n=nngray_runs(planes,runs),bytes=0;
    if (whole) { n=1;runs[0]=(struct nngray_run){0,NNGRAY_FRAME}; }
    for (unsigned i=0;i<n;++i) bytes+=runs[i].length;
    /* SPI byte cost plus syscall/addressing and 0.5 ms scheduling margin.
     * Measured worst-case interference is reported, not guaranteed bounded. */
    unsigned minimum=bytes*5u+n*40u+500u;
    if (!valid(&c,minimum)) {
        printf("grayfreq: pulse needs >=%u us for %u bytes/%u runs\n",minimum,bytes,n);free(planes);return 2;
    }
    input=sys_open("/dev/input",O_RDONLY|O_NONBLOCK);
    if (input<0) { e=input;goto done; }
    lcd=sys_open("/dev/lcd",O_WRONLY);
    if (lcd<0) { e=lcd;goto done; }
    struct timing s={0};uint32_t start=sys_uptime(),next=0;
    int changed=1;e=0;
    for (;;) {
        struct setting proposed=c;
        struct nn_input_event events[4]={0};
        int got=sys_read(input,events,sizeof events);
        if (got<0 && got!=SYS_EAGAIN) { e=got;break; }
        for (int i=0;i<got/(int)sizeof events[0];++i) {
            struct nn_input_event *ev=&events[i];if (!ev->value) continue;
            unsigned key=ev->code;
            if (ev->type==NN_INPUT_PAD && key>=1 && key<=7) {
                index=key-1;proposed.period=1000000u/rates[index];automatic=0;
            }
            if (ev->type!=NN_INPUT_KEY) continue;
            if (key==NN_KEY_ESC || key==NN_KEY_ENTER) goto finished;
            if (key>=NN_KEY_1 && key<NN_KEY_1+7) { index=key-NN_KEY_1;proposed.period=1000000u/rates[index];automatic=0; }
            if (key==NN_KEY_A+5) { proposed.scan^=1;automatic=0; } /* F */
            if (key==NN_KEY_A) { proposed.period+=50;automatic=0; }
            if (key==NN_KEY_A+3) { proposed.period-=50;automatic=0; } /* D */
            if (key==NN_KEY_A+16) { ++proposed.period;automatic=0; } /* Q */
            if (key==NN_KEY_A+4) { --proposed.period;automatic=0; } /* E */
            if (key==NN_KEY_UP && proposed.duty<49) ++proposed.duty;
            if (key==NN_KEY_DOWN && proposed.duty>1) --proposed.duty;
            if (key==NN_KEY_A+19) { automatic=!automatic;changed=1; } /* T */
            if (key==NN_KEY_SPACE) { index=next_rate(c.period);proposed.period=1000000u/rates[index];automatic=0; }
        }
        if (automatic && !changed && sys_uptime()-s.start>=8000) {
            index=next_rate(c.period);proposed.period=1000000u/rates[index];
        }
        if (memcmp(&proposed,&c,sizeof c)) {
            if (valid(&proposed,minimum)) { c=proposed;changed=1; }
            else { automatic=0;printf("grayfreq: rejected; pulse needs >=%u us\n",minimum); }
        }
        if (nn_interrupted()) { e=SYS_EINTR;break; }
        if (seconds && sys_uptime()-start>=seconds*1000u) break;
        if (changed) {
            if (s.cycles) report(&s);
            scene(planes,&c);
            e=sys_lcdmode(c.scan ? NN_LCD_FAST : NN_LCD_NORMAL);if (e<0) break;
            struct nngray_run full={0,NNGRAY_FRAME};e=send(lcd,planes,&full,1);if (e<0) break;
            unsigned mhz=1000000000u/c.period;
            printf("grayfreq: %u.%03u Hz, %u us, light/dark %u/%u%% S%u, %u bytes/%u runs, auto %u\n",
                   mhz/1000,mhz%1000,c.period,c.duty,100-c.duty,c.scan,bytes,n,automatic);
            sys_sleep(200);
            memset(&s,0,sizeof s);s.start=sys_uptime();next=micros();changed=0;
        }
        uint32_t at=until(next);late(&s,at,next);
        if ((int32_t)(at-next)>100) { next=at;++s.restarts; }
        e=send(lcd,planes,runs,n);if (e<0) break;
        unsigned tx=micros()-at;if (tx>s.txmax) s.txmax=tx;
        uint32_t due=next+c.period*c.duty/100u;
        at=until(due);late(&s,at,due);
        e=send(lcd,planes+NNGRAY_FRAME,runs,n);if (e<0) break;
        tx=micros()-at;if (tx>s.txmax) s.txmax=tx;
        next+=c.period;++s.cycles;
    }
finished:
    report(&s);
done:
    if (lcd>=0) sys_close(lcd);
    if (input>=0) sys_close(input);
    free(planes);
    if (e<0) { printf("grayfreq: %s\n",errstr(e));return e==SYS_EINTR ? 130 : 1; }
    return 0;
usage:
    puts("usage: grayfreq [-r HZ|-p US] [-d 1..49] [-s 0|1] [-t SECS] [-a] [-w]");
    return 2;
}
