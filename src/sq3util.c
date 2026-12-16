/*
 *      hptUtil - purge, pack, link and sort utility for HPT
 *      SQLite3 (.sq3) area operations via SMAPI.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <huskylib/compiler.h>
#include <huskylib/huskylib.h>
#include <huskylib/cvtdate.h>
#include <huskylib/strext.h>
#include <smapi/msgapi.h>
#include <smapi/api_sq3.h>
#include <fidoconf/fidoconf.h>

#include <sq3util.h>

extern void OutScreen(char * str, ...);

extern char jam_by_crc;
extern int linkmsgs;
extern unsigned long areaOldSize;
extern unsigned long areaNewSize;

static unsigned long sq3_file_size(const char * base)
{
    struct stat sb;
    size_t cap        = strlen(base) + 16;
    char * path       = (char *)malloc(cap);
    unsigned long sum = 0;

    if(!path)
    {
        return 0;
    }

    sprintf(path, "%s%s", base, EXT_SQ3FILE);
    if(stat(path, &sb) == 0)
    {
        sum += (unsigned long)sb.st_size;
    }

    sprintf(path, "%s.sq3-wal", base);
    if(stat(path, &sb) == 0)
    {
        sum += (unsigned long)sb.st_size;
    }

    free(path);
    return sum;
}

static int sq3_check_supported(const s_area * area)
{
    if((MsgSupportedTypes() & MSGTYPE_SQLITE) == 0)
    {
        OutScreen("\nError: area '%s' uses SQLite (.sq3), which is not supported in this build of smapi.\n",
                  area && area->areaName ? area->areaName : "");
        return 0;
    }

    return 1;
}

unsigned int Sq3SortArea(s_area * area)
{
    HAREA mh;
    dword min_lr    = 0;
    dword max_lr    = 0;
    dword after_uid = 0;
    unsigned int sorted = 0;

    if(!sq3_check_supported(area))
    {
        return 0;
    }

    mh = MsgOpenArea((byte *)area->fileName, MSGAREA_NORMAL, MSGTYPE_SQLITE);

    if(!mh)
    {
        return 0;
    }

    Sqlite_LastreadRange(mh, &min_lr, &max_lr);
    after_uid = (mh->high_water > max_lr) ? mh->high_water : max_lr;
    Sqlite_SortUnread(mh, after_uid, &sorted);
    MsgCloseArea(mh);
    return sorted;
}

void Sq3PurgeArea(s_area * area, long * oldmsgs, long * purged)
{
    HAREA mh;
    dword min_lr = 0;
    dword max_lr = 0;
    dword num_msg, i, cur_msgn;
    dword curtime = (dword)(time(NULL) + gettz());

    *oldmsgs = 0;
    *purged  = 0;

    if(!sq3_check_supported(area))
    {
        return;
    }

    mh = MsgOpenArea((byte *)area->fileName, MSGAREA_NORMAL, MSGTYPE_SQLITE);

    if(!mh)
    {
        return;
    }

    if(MsgLock(mh) != 0)
    {
        MsgCloseArea(mh);
        return;
    }

    Sqlite_LastreadRange(mh, &min_lr, &max_lr);

    num_msg  = MsgGetNumMsg(mh);
    *oldmsgs = (long)num_msg;

    for(i = 1, cur_msgn = 1; i <= num_msg; i++)
    {
        JAMHDR hdr;
        dword msgtime;
        int kill_it = 0;

        if(Sqlite_GetHdr(mh, cur_msgn, &hdr) != 0)
        {
            cur_msgn++;
            continue;
        }

        if(hdr.Attribute & JMSG_LOCKED)
        {
            cur_msgn++;
            continue;
        }

        if((hdr.Attribute & JMSG_LOCAL) == JMSG_LOCAL &&
           (hdr.Attribute & JMSG_SENT) != JMSG_SENT)
        {
            cur_msgn++;
            continue;
        }

        if(area->keepUnread && min_lr < hdr.MsgNum)
        {
            cur_msgn++;
            continue;
        }

        if(area->killRead && min_lr >= hdr.MsgNum)
        {
            kill_it = 1;
        }
        else if(area->purge)
        {
            unsigned long max_age = (unsigned long)area->purge * 86400UL;
            msgtime = (hdr.Attribute & JMSG_LOCAL) ? hdr.DateWritten : hdr.DateProcessed;

            if(curtime > msgtime && (unsigned long)(curtime - msgtime) > max_age)
            {
                kill_it = 1;
            }
        }

        if(!kill_it && area->max && MsgGetNumMsg(mh) > area->max)
        {
            kill_it = 1;
        }

        if(kill_it)
        {
            MsgKillMsg(mh, cur_msgn);
            (*purged)++;
        }
        else
        {
            cur_msgn++;
        }
    }

    MsgUnlock(mh);
    MsgCloseArea(mh);
}

void Sq3PackArea(s_area * area)
{
    HAREA mh;

    if(!sq3_check_supported(area))
    {
        areaOldSize = 0;
        areaNewSize = 0;
        return;
    }

    areaOldSize = sq3_file_size(area->fileName);
    areaNewSize = areaOldSize;
    mh          = MsgOpenArea((byte *)area->fileName, MSGAREA_NORMAL, MSGTYPE_SQLITE);

    if(!mh)
    {
        return;
    }

    Sqlite_CompactArea(mh);
    MsgCloseArea(mh);
    areaNewSize = sq3_file_size(area->fileName);
}

typedef struct
{
    dword  uid;
    dword  msgid_crc;
    dword  reply_crc;
    char * msgid;
    char * reply;
    dword  reply_to;
    dword  reply_1st;
    dword  reply_next;
    dword  last_reply_idx;
    dword  old_to;
    dword  old_1st;
    dword  old_next;
} sq3_link_node_t;

static dword sq3_hash_u32(dword v)
{
    v ^= v >> 16;
    v *= 0x45d9f3bUL;
    v ^= v >> 16;
    return v;
}

static dword sq3_hash_str_ci(const char * s)
{
    dword h = 2166136261UL;
    const unsigned char * p = (const unsigned char *)s;

    while(*p)
    {
        unsigned char c = (unsigned char)tolower(*p++);
        h ^= (dword)c;
        h *= 16777619UL;
    }

    return h;
}

void Sq3LinkArea(s_area * area)
{
    HAREA mh;
    dword n, i;
    sq3_link_node_t * nodes;
    dword * htab;
    size_t ht_cap = 16;
    size_t ht_mask;

    linkmsgs = 0;

    if(!sq3_check_supported(area))
    {
        return;
    }

    mh = MsgOpenArea((byte *)area->fileName, MSGAREA_NORMAL, MSGTYPE_SQLITE);

    if(!mh)
    {
        return;
    }

    if(MsgLock(mh) != 0)
    {
        MsgCloseArea(mh);
        return;
    }

    n = MsgGetNumMsg(mh);

    if(n < 2)
    {
        MsgUnlock(mh);
        MsgCloseArea(mh);
        return;
    }

    while(ht_cap < (size_t)n * 2 && ht_cap <= ((size_t)-1) / 2)
    {
        ht_cap <<= 1;
    }

    ht_mask = ht_cap - 1;
    nodes   = (sq3_link_node_t *)calloc(n, sizeof(sq3_link_node_t));
    htab    = (dword *)calloc(ht_cap, sizeof(dword));

    if(!nodes || !htab)
    {
        free(htab);
        free(nodes);
        MsgUnlock(mh);
        MsgCloseArea(mh);
        return;
    }

    /* Pass 1: read headers/kludges and populate open-addressed hash table */
    for(i = 0; i < n; i++)
    {
        JAMHDR hdr;
        int has_msgid;

        if(Sqlite_GetHdr(mh, i + 1, &hdr) != 0)
        {
            continue;
        }

        nodes[i].uid       = hdr.MsgNum;
        nodes[i].msgid_crc = hdr.MsgIdCRC;
        nodes[i].reply_crc = hdr.ReplyCRC;
        nodes[i].old_to    = hdr.ReplyTo;
        nodes[i].old_1st   = hdr.Reply1st;
        nodes[i].old_next  = hdr.ReplyNext;

        if(!jam_by_crc)
        {
            nodes[i].msgid = Sqlite_GetKludge(mh, i + 1, JAMSFLD_MSGID);
            nodes[i].reply = Sqlite_GetKludge(mh, i + 1, JAMSFLD_REPLYID);
        }

        has_msgid = jam_by_crc ? (nodes[i].msgid_crc != 0xFFFFFFFFUL) : (nodes[i].msgid != NULL);

        if(has_msgid)
        {
            dword h     = jam_by_crc ? sq3_hash_u32(nodes[i].msgid_crc)
                                     : sq3_hash_str_ci(nodes[i].msgid);
            size_t slot = (size_t)h & ht_mask;

            while(htab[slot] != 0)
            {
                slot = (slot + 1) & ht_mask;
            }

            htab[slot] = i + 1;
        }
    }

    /* Pass 2: resolve reply parents in O(1) expected time and append to tail */
    for(i = 0; i < n; i++)
    {
        int has_reply;
        dword h;
        size_t slot;

        if(nodes[i].uid == 0)
        {
            continue;
        }

        has_reply = jam_by_crc ? (nodes[i].reply_crc != 0xFFFFFFFFUL) : (nodes[i].reply != NULL);

        if(!has_reply)
        {
            continue;
        }

        h    = jam_by_crc ? sq3_hash_u32(nodes[i].reply_crc)
                          : sq3_hash_str_ci(nodes[i].reply);
        slot = (size_t)h & ht_mask;

        while(htab[slot] != 0)
        {
            dword j = htab[slot] - 1;
            int match;

            if(j != i)
            {
                if(jam_by_crc)
                {
                    match = (nodes[j].msgid_crc == nodes[i].reply_crc);
                }
                else
                {
                    match = (nodes[j].msgid != NULL &&
                             stricmp(nodes[j].msgid, nodes[i].reply) == 0);
                }

                if(match)
                {
                    nodes[i].reply_to = nodes[j].uid;

                    if(nodes[j].reply_1st == 0)
                    {
                        nodes[j].reply_1st      = nodes[i].uid;
                        nodes[j].last_reply_idx = i;
                    }
                    else
                    {
                        nodes[nodes[j].last_reply_idx].reply_next = nodes[i].uid;
                        nodes[j].last_reply_idx                   = i;
                    }

                    break;
                }
            }

            slot = (slot + 1) & ht_mask;
        }
    }

    free(htab);

    /* Pass 3: persist modified reply links under the same lock */
    for(i = 0; i < n; i++)
    {
        if(nodes[i].uid != 0 &&
           (nodes[i].reply_to != nodes[i].old_to ||
            nodes[i].reply_1st != nodes[i].old_1st ||
            nodes[i].reply_next != nodes[i].old_next))
        {
            if(Sqlite_WriteReplyLinks(mh, i + 1,
                                      nodes[i].reply_to,
                                      nodes[i].reply_1st,
                                      nodes[i].reply_next) == 0)
            {
                linkmsgs++;
            }
        }

        free(nodes[i].msgid);
        free(nodes[i].reply);
    }

    MsgUnlock(mh);
    free(nodes);
    MsgCloseArea(mh);
}
