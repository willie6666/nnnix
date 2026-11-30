/* SPDX-License-Identifier: GPL-3.0-or-later */
/* LCD timing investigation. This is a frequency/scan-setting comparison,
 * NOT phase locking: the board exposes no display synchronization signal.
 * -m apo|inv|ram  -p PERIOD_US  -r HZ  -d ON_PERCENT  -f (scan setting 1)
 * -a: alternate S0/40, S1/40, S1/50, S0/50 every 8 seconds. -q: blank RAM.
 * -b: RAM/S1/40Hz/44%, cycle write orders. -o std|rev|ltr|rtl.
 */
#include "nnnix.h"
#include "../../arch/nuc140/regs.h"

struct config { unsigned period, duty, method, fast, order; };
struct stats { uint32_t start, cycles, dark, light, late, worst, restarted, txmax; };
static const unsigned rates[] = {30,35,38,40,42,45,47,50,60,75,100,150,250};

static uint32_t micros(void)
{
    uint32_t a,b,ticks;
    do { a=sys_uptime(); ticks=SYST_CVR; b=sys_uptime(); } while (a!=b);
    uint32_t period=SYST_RVR+1;
    return a*1000u+(period-1u-ticks)*1000u/period;
}

static uint32_t until(uint32_t deadline)
{
    for (;;) {
        uint32_t now=micros();
        int32_t left=(int32_t)(deadline-now);
        if (left<=0) return now;
        if (left>1500) sys_sleep((unsigned)(left-500)/1000u);
    }
}

static void lateness(struct stats *s,uint32_t now,uint32_t deadline)
{
    int32_t late=(int32_t)(now-deadline);
    if (late>100) ++s->late;
    if (late>0 && (uint32_t)late>s->worst) s->worst=(uint32_t)late;
}

static const char *method_name(unsigned method)
{
    return method==0 ? "APO" : method==1 ? "INV" : "RAM";
}

static const char *order_name(unsigned order)
{
    return order==0 ? "STD" : order==1 ? "REV" : order==2 ? "LTR" : "RTL";
}

static int valid(const struct config *c)
{
    if (c->period<1000 || c->period>200000 || c->duty>100 || c->method>2 || c->fast>1 || c->order>3) return 0;
    if (c->method==2 && c->duty && c->duty<100) {
        unsigned on=c->period*c->duty/100;
        unsigned budget=c->order>=2 ? 9000 : 6000;
        if (on<budget || c->period-on<budget) return 0;
    }
    return 1;
}

static int write_run(int lcd,const uint8_t *frame,unsigned offset,unsigned length)
{
    int e=sys_lseek(lcd,(int32_t)offset,SEEK_SET);
    if (e<0) return e;
    int n=sys_write(lcd,frame+offset,length);
    return n==(int)length ? 0 : n<0 ? n : SYS_EIO;
}

static int write_frame(int lcd,const uint8_t *frame,unsigned order)
{
    if (!order) return write_run(lcd,frame,0,1024);
    if (order==1) {
        for (unsigned page=8;page--;) {
            int e=write_run(lcd,frame,page*128,128);
            if (e<0) return e;
        }
    } else {
        /* Cover all eight pages of one 16-pixel-wide strip before moving
         * horizontally. Both pulse edges use the same fixed order. */
        for (unsigned strip=0;strip<8;++strip) {
            unsigned x=(order==2 ? strip : 7-strip)*16;
            for (unsigned page=0;page<8;++page) {
                int e=write_run(lcd,frame,page*128+x,16);
                if (e<0) return e;
            }
        }
    }
    return 0;
}

static int edge(int lcd,const uint8_t *frames,const struct config *c,int dark)
{
    if (c->method==2) {
        return write_frame(lcd,frames+(dark ? 1024 : 0),c->order);
    }
    return sys_lcdmode((c->fast ? NN_LCD_FAST : 0) |
                      (dark ? (c->method ? NN_LCD_INVERT : NN_LCD_ALL_ON) : 0));
}

static void text(uint8_t *frame,int x,int y,const char *s)
{
    for (;*s;++s,x+=4) {
        unsigned c=(unsigned char)*s;
        if (c<32 || c>127) c='?';
        unsigned glyph=__nn_lib->font3x5[c-32];
        for (unsigned dx=0;dx<3;++dx) for (unsigned dy=0;dy<5;++dy)
            if ((glyph>>(5*dx+dy))&1u) frame[x+dx+((y+dy)/8)*128]|=1u<<((y+dy)%8);
    }
}

static void draw(uint8_t *frame,const struct config *c,int blank,unsigned ab)
{
    memset(frame,0,1024);
    if (blank) return;
    char line[33];
    unsigned mhz=1000000000u/c->period;
    snprintf(line,sizeof line,"%s S%u %u.%03uHZ %s",method_name(c->method),c->fast,mhz/1000,mhz%1000,order_name(c->order));
    text(frame,0,0,line);
    snprintf(line,sizeof line,"%uUS ON%u%% A/B:%u",c->period,c->duty,ab+1);
    text(frame,0,7,line);
    text(frame,0,47,"O:ORDER F:SCAN M:METHOD");
    text(frame,0,53,"A/D:50US Q/E:1US T:AUTO");
    text(frame,0,59,"ARROWS:HZ/DUTY ESC:EXIT");
}

static void ab_config(struct config *c,unsigned ab)
{
    c->fast=(ab==1 || ab==2);
    c->period=ab<2 ? 25000 : 20000;
}

static int number(const char *s,unsigned max,unsigned *value)
{
    unsigned n=0;
    if (!*s) return 0;
    for (;*s;++s) {
        if (*s<'0' || *s>'9') return 0;
        n=n*10u+(unsigned)(*s-'0');
        if (n>max) return 0;
    }
    *value=n; return 1;
}

static void report(struct stats *s)
{
    uint32_t ms=sys_uptime()-s->start, span=ms, count=s->cycles;
    while (count>UINT32_MAX/10000u) { count>>=1;span>>=1; }
    unsigned tenths=span ? count*10000u/span : 0;
    printf("lcdphase: %u cycles/%u ms %u.%u Hz, dark/light %u/%u us, late>100us %u max %u us restart %u txmax %u us\n",
           s->cycles,ms,tenths/10,tenths%10,s->dark,s->light,s->late,s->worst,s->restarted,s->txmax);
}

int main(int argc,char **argv)
{
    struct config c={25000,50,0,0,0};
    unsigned seconds=0,ab=0;
    int automatic=0,blank=0,order_cycle=0;
    for (int i=1;i<argc;++i) {
        unsigned *v,max,rate=0;
        if (!strcmp(argv[i],"-f")) { c.fast=1;continue; }
        if (!strcmp(argv[i],"-a")) { automatic=1;continue; }
        if (!strcmp(argv[i],"-b")) {
            c=(struct config){25000,44,2,1,0};order_cycle=automatic=1;continue;
        }
        if (!strcmp(argv[i],"-q")) { blank=1;continue; }
        if (!strcmp(argv[i],"-o") && i+1<argc) {
            const char *o=argv[++i];
            if (!strcmp(o,"std")) c.order=0;
            else if (!strcmp(o,"rev")) c.order=1;
            else if (!strcmp(o,"ltr")) c.order=2;
            else if (!strcmp(o,"rtl")) c.order=3;
            else goto usage;
            continue;
        }
        if (!strcmp(argv[i],"-m") && i+1<argc) {
            const char *m=argv[++i];
            if (!strcmp(m,"apo")) c.method=0;
            else if (!strcmp(m,"inv")) c.method=1;
            else if (!strcmp(m,"ram")) c.method=2;
            else goto usage;
            continue;
        }
        if (!strcmp(argv[i],"-p")) { v=&c.period;max=200000; }
        else if (!strcmp(argv[i],"-r")) { v=&rate;max=1000; }
        else if (!strcmp(argv[i],"-d")) { v=&c.duty;max=100; }
        else if (!strcmp(argv[i],"-t")) { v=&seconds;max=3600; }
        else goto usage;
        if (++i==argc || !number(argv[i],max,v)) goto usage;
        if (v==&rate) { if (rate<5) goto usage; c.period=1000000u/rate; }
    }
    if (automatic && !order_cycle) ab_config(&c,ab);
    if (!valid(&c)) goto usage;
    uint8_t *frames=malloc(2048);
    int lcd=-1,input=-1,e=SYS_ENOMEM;
    if (!frames) goto done;
    memset(frames+1024,0xff,1024);
    input=sys_open("/dev/input",O_RDONLY|O_NONBLOCK);
    if (input<0) { e=input;goto done; }
    lcd=sys_open("/dev/lcd",O_WRONLY);
    if (lcd<0) { e=lcd;goto done; }
    struct stats s={0};
    uint32_t start=sys_uptime(),next=0,white_start=0;
    int changed=1,pending=0,solid_drawn=0;
    e=0;
    for (;;) {
        struct config proposal=c;
        struct nn_input_event events[4]={0};
        int n=sys_read(input,events,sizeof events);
        if (n<0 && n!=SYS_EAGAIN) { e=n;break; }
        for (int i=0;i<n/(int)sizeof events[0];++i) {
            struct nn_input_event *ev=&events[i];
            if (!ev->value) continue;
            if (ev->type==NN_INPUT_PAD && ev->code>=1 && ev->code<=4) {
                if (order_cycle) proposal.order=ev->code-1;
                else { ab=ev->code-1;ab_config(&proposal,ab); }
                automatic=0;
            }
            if (ev->type!=NN_INPUT_KEY) continue;
            unsigned key=ev->code;
            if (key==NN_KEY_ENTER || key==NN_KEY_ESC) goto finished;
            if (key==NN_KEY_A+5) { proposal.fast^=1;automatic=0; } /* F */
            if (key==NN_KEY_A+12) { proposal.method=(proposal.method+1)%3;automatic=0; } /* M */
            if (key==NN_KEY_A+14) { proposal.order=(proposal.order+1)%4;automatic=0; } /* O */
            if (key==NN_KEY_SPACE) {
                if (order_cycle) proposal.order=(proposal.order+1)%4;
                else { ab=(ab+1)%4;ab_config(&proposal,ab); }
                automatic=0;
            }
            if (key==NN_KEY_A+19) { /* T */
                automatic=!automatic;changed=1;
                if (automatic && !order_cycle) { ab=0;ab_config(&proposal,ab); }
            }
            if (key==NN_KEY_A) { proposal.period+=50;automatic=0; }
            if (key==NN_KEY_A+3) { proposal.period-=50;automatic=0; } /* D */
            if (key==NN_KEY_A+16) { ++proposal.period;automatic=0; } /* Q */
            if (key==NN_KEY_A+4) { --proposal.period;automatic=0; } /* E */
            if (key==NN_KEY_UP) proposal.duty=proposal.duty<95 ? proposal.duty+5 : 100;
            if (key==NN_KEY_DOWN) proposal.duty=proposal.duty>5 ? proposal.duty-5 : 0;
            if (key>=NN_KEY_1 && key<NN_KEY_1+4) {
                static const unsigned duties[]={0,44,56,100};proposal.duty=duties[key-NN_KEY_1];
            }
            if (key==NN_KEY_1+4) proposal.duty=50;
            if (key==NN_KEY_RIGHT) for (unsigned j=0;j<sizeof rates/sizeof rates[0];++j)
                if (1000000u/rates[j]<c.period) { proposal.period=1000000u/rates[j];automatic=0;break; }
            if (key==NN_KEY_LEFT) for (unsigned j=sizeof rates/sizeof rates[0];j--;)
                if (1000000u/rates[j]>c.period) { proposal.period=1000000u/rates[j];automatic=0;break; }
        }
        if (automatic && !changed && sys_uptime()-s.start>=8000) {
            if (order_cycle) proposal.order=(proposal.order+1)%4;
            else { ab=(ab+1)%4;ab_config(&proposal,ab); }
        }
        if (memcmp(&proposal,&c,sizeof c)) {
            if (valid(&proposal)) { c=proposal;changed=1; }
            else puts("lcdphase: rejected; RAM pulse needs 6000us (STD/REV) or 9000us (LTR/RTL)");
        }
        if (nn_interrupted()) { e=SYS_EINTR;break; }
        if (seconds && sys_uptime()-start>=seconds*1000u) break;
        if (changed) {
            if (pending) s.light+=micros()-white_start;
            pending=0;
            if (s.cycles) report(&s);
            e=sys_lcdmode(c.fast ? NN_LCD_FAST : NN_LCD_NORMAL);
            if (e<0) break;
            draw(frames,&c,blank,ab);
            e=write_frame(lcd,frames,c.method==2 ? c.order : 0);
            if (e<0) break;
            unsigned mhz=1000000000u/c.period;
            printf("lcdphase: %s S%u period %u us (%u.%03u Hz) duty %u%% %s AB%u auto %u orders %u\n",
                   method_name(c.method),c.fast,c.period,mhz/1000,mhz%1000,c.duty,order_name(c.order),ab+1,automatic,order_cycle);
            if (!blank) sys_sleep(250); /* brief normal caption, outside the measured window */
            memset(&s,0,sizeof s);s.start=sys_uptime();next=micros();changed=solid_drawn=0;
        }
        if (!c.duty || c.duty==100) {
            if (!solid_drawn) { e=edge(lcd,frames,&c,c.duty!=0);if (e<0) break;solid_drawn=1; }
            sys_sleep(10);continue;
        }
        uint32_t at=until(next);
        if (pending) s.light+=at-white_start;
        pending=0;
        lateness(&s,at,next);
        if ((int32_t)(at-next)>100) { next=at;++s.restarted; }
        e=edge(lcd,frames,&c,1);
        if (e<0) break;
        unsigned tx=micros()-at;if (tx>s.txmax) s.txmax=tx;
        uint32_t deadline=next+c.period*c.duty/100u;
        uint32_t end=until(deadline);
        lateness(&s,end,deadline);
        s.dark+=end-at;white_start=end;
        e=edge(lcd,frames,&c,0);
        if (e<0) break;
        tx=micros()-end;if (tx>s.txmax) s.txmax=tx;
        pending=1;next+=c.period;++s.cycles;
    }
finished:
    if (pending) s.light+=micros()-white_start;
    report(&s);
done:
    if (lcd>=0) { int r=sys_lcdmode(NN_LCD_NORMAL);if (e>=0 && r<0) e=r;sys_close(lcd); }
    if (input>=0) sys_close(input);
    free(frames);
    if (e<0) { printf("lcdphase: %s\n",errstr(e));return e==SYS_EINTR ? 130 : 1; }
    return 0;
usage:
    puts("usage: lcdphase [-t SECS] [-m apo|inv|ram] [-p US|-r HZ] [-d 0..100] [-f] [-a|-b] [-q] [-o std|rev|ltr|rtl]");
    return 2;
}
