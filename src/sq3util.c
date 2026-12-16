/*
 *      hptUtil - purge, pack, link and sort utility for HPT
 *      SQLite3 (.sq3) area operations via SMAPI.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <huskylib/compiler.h>
#include <huskylib/huskylib.h>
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
    dword min_lr = 0;
    dword max_lr = 0;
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
    Sqlite_SortUnread(mh, max_lr, &sorted);
    MsgCloseArea(mh);
    return sorted;
}

void Sq3PurgeArea(s_area * area, long * oldmsgs, long * purged)
{
    HAREA mh;
    dword min_lr = 0;
    dword max_lr = 0;
    dword num_msg, i, cur_msgn;
    dword curtime = (dword)time(NULL);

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

    Sqlite_LastreadRange(mh, &min_lr, &max_lr);
    MsgLock(mh);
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
            msgtime = (hdr.Attribute & JMSG_LOCAL) ? hdr.DateWritten : hdr.DateProcessed;

            if(curtime > msgtime && (dword)(curtime - msgtime) > (area->purge * 24 * 60 * 60))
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
    dword  old_to;
    dword  old_1st;
    dword  old_next;
} sq3_link_node_t;

void Sq3LinkArea(s_area * area)
{
    HAREA mh;
    dword n, i, j;
    sq3_link_node_t * nodes;

    linkmsgs = 0;

    if(!sq3_check_supported(area))
    {
        return;
    }

    mh       = MsgOpenArea((byte *)area->fileName, MSGAREA_NORMAL, MSGTYPE_SQLITE);

    if(!mh)
    {
        return;
    }

    n = MsgGetNumMsg(mh);

    if(n < 2)
    {
        MsgCloseArea(mh);
        return;
    }

    nodes = (sq3_link_node_t *)calloc(n, sizeof(sq3_link_node_t));

    if(!nodes)
    {
        MsgCloseArea(mh);
        return;
    }

    for(i = 0; i < n; i++)
    {
        JAMHDR hdr;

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
    }

    for(i = 0; i < n; i++)
    {
        int has_reply = jam_by_crc ? (nodes[i].reply_crc != 0xFFFFFFFFUL) : (nodes[i].reply != NULL);

        if(!has_reply)
        {
            continue;
        }

        for(j = 0; j < n; j++)
        {
            int match;

            if(i == j)
            {
                continue;
            }

            if(jam_by_crc)
            {
                match = (nodes[j].msgid_crc != 0xFFFFFFFFUL &&
                         nodes[j].msgid_crc == nodes[i].reply_crc);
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
                    nodes[j].reply_1st = nodes[i].uid;
                }
                else
                {
                    dword cur = nodes[j].reply_1st;
                    dword k;

                    for(k = 0; k < n; k++)
                    {
                        if(nodes[k].uid == cur)
                        {
                            if(nodes[k].reply_next == 0)
                            {
                                nodes[k].reply_next = nodes[i].uid;
                                break;
                            }

                            cur = nodes[k].reply_next;
                            k   = (dword)-1;
                        }
                    }
                }

                break;
            }
        }
    }

    MsgLock(mh);

    for(i = 0; i < n; i++)
    {
        if(nodes[i].reply_to != nodes[i].old_to ||
           nodes[i].reply_1st != nodes[i].old_1st ||
           nodes[i].reply_next != nodes[i].old_next)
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
