/* Device-to-file selection shared with the host contract fixture.
 * Descriptor identities describe hardware; table identities describe language mappings. */
#ifndef MIME_LAYOUT_SELECT_H
#define MIME_LAYOUT_SELECT_H
static inline int LayoutSelectFile(unsigned type,unsigned subtype,unsigned primary_type,unsigned primary_subtype,
                                   unsigned forced,unsigned count,const unsigned (*devices)[2])
{
    if(forced||(type==primary_type&&subtype==primary_subtype))return -1;
    for(unsigned i=0;i<count;i++)if(devices[i][0]==type&&devices[i][1]==subtype)return (int)i;
    return -1;
}
#endif
