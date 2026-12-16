#ifndef __SQ3UTIL_H__
#define __SQ3UTIL_H__

unsigned int Sq3SortArea(s_area * area);
void Sq3PurgeArea(s_area * area, long * oldmsgs, long * purged);
void Sq3LinkArea(s_area * area);
void Sq3PackArea(s_area * area);

#endif
