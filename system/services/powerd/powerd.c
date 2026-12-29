#include "policy.h"
#include <stddef.h>
#include <stdio.h>

#define CLIENTS 16
#define SUPPLIES 16
static mx_handle_t clients[CLIENTS];
static power_status_t snapshot;
static void refresh(mx_handle_t system) {
    mx_power_supply_record_t records[SUPPLIES];
    uint32_t actual = 0, avail = 0;
    mx_status_t st = mx_object_query(system,MX_INFO_POWER_SUPPLIES,records,
                                     sizeof(records),&actual,&avail);
    if(st == MX_OK && actual <= SUPPLIES && actual == avail)
        power_summarize(records,actual,&snapshot);
    else {
        power_summarize(NULL,0,&snapshot);
        snapshot.status = st == MX_OK ? MX_ERR_INVALID_ARGS : st;
    }
}
int main(void) {
    mx_handle_t system, root, service;
    mx_status_t st = mx_system_open(&system);
    if(st == MX_OK) st = mx_svc_root(&root);
    if(st == MX_OK) st = mx_svc_register(root,POWER_SERVICE,&service);
    if(st != MX_OK) {
        fprintf(stderr,"powerd: startup failed (%d)\n",st);
        return 1;
    }
    for(unsigned i=0;i<CLIENTS;++i) clients[i] = MX_HANDLE_INVALID;
    mx_time_t next = 0;
    for(;;) {
        mx_time_t now = mx_clock_get_monotonic();
        if(now >= next) {
            refresh(system);
            next = mx_clock_get_monotonic() + MX_SEC(5);
        }
        mx_waitset_t ws;
        mx_wait_result_t ready[CLIENTS+1];
        uint32_t n = 0;
        mx_waitset_init(&ws);
        mx_waitset_add(&ws,service,MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,CLIENTS);
        for(unsigned i=0;i<CLIENTS;++i)
            if(clients[i] != MX_HANDLE_INVALID)
                mx_waitset_add(&ws,clients[i],MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED,i);
        st = mx_waitset_wait(&ws,MX_MSEC(500),ready,CLIENTS+1,&n);
        if(st != MX_OK)
            continue;
        for(unsigned j=0;j<n;++j) {
            unsigned i = ready[j].cookie;
            if(i == CLIENTS) {
                if(!(ready[j].pending & MX_SIGNAL_READABLE)) return 1;
                mx_handle_t ch;
                /* Limit accepted connections per iteration. */
                for(unsigned k=0;k<CLIENTS && mx_svc_accept(service,0,&ch)==MX_OK;++k) {
                    unsigned slot = 0;
                    while(slot<CLIENTS && clients[slot]!=MX_HANDLE_INVALID) ++slot;
                    if(slot==CLIENTS) mx_handle_close(ch);
                    else clients[slot]=ch;
                }
            } else if(i < CLIENTS && clients[i]!=MX_HANDLE_INVALID) {
                uint32_t req = 0, bytes = 0, handles = 0;
                if((ready[j].pending & MX_SIGNAL_READABLE) &&
                   mx_channel_read(clients[i],&req,sizeof(req),NULL,0,&bytes,&handles)==MX_OK &&
                   bytes==sizeof(req) && !handles && req==POWER_PROTOCOL)
                    mx_channel_write(clients[i],&snapshot,sizeof(snapshot),NULL,0);
                mx_handle_close(clients[i]);
                clients[i]=MX_HANDLE_INVALID;
            }
        }
    }
}
