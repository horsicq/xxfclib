/* Copyright (c) 2026 hors<horsicq@gmail.com> */

/* Private "PKFK" end-record ZIP adapter (FK Setup self-extractors): an ordinary
 * ZIP behind the program whose 22-byte end record is spelled "PKFK" instead of
 * PK\5\6 and whose offsets count from the first local header. The view shows
 * the standard signature to the native reader; no executable code is run. */
#ifndef XX_FK_ZIP_H
#define XX_FK_ZIP_H
static int sfx_fk_zip_ensure(xx_sfx_zipcentral*r,xx_pd_struct*pd)
{
 Abstractformat*f=&r->format;uint8_t h[2],end[22],local[4];int64_t size=pm_available(f),eocd,directory,start,low,cursor;uint32_t declared,offset;uint16_t count;unsigned i;sfx_carrier_view*view=NULL;bool initialized=false,ok=false;
 if(size<86||!pm_read(f,0,h,2)||h[0]!='M'||h[1]!='Z')return 0;
 eocd=size-22;if(!pm_read(f,eocd,end,sizeof(end))||xx_rt_memcmp(end,"PKFK",4))return 0;
 if(xx_data_get_u16(end+4,2,0,false)||xx_data_get_u16(end+6,2,0,false)||xx_data_get_u16(end+20,2,0,false))return 0;
 count=xx_data_get_u16(end+10,2,0,false);declared=xx_data_get_u32(end+12,4,0,false);offset=xx_data_get_u32(end+16,4,0,false);
 if(!count||count>4096U||count!=xx_data_get_u16(end+8,2,0,false)||declared>(uint64_t)eocd)return 0;
 directory=eocd-(int64_t)declared;if((uint64_t)directory<offset)return 0;
 start=directory-(int64_t)offset;
 if(carrier_stop(pd)||!executable_carrier_carrier(f,&low,false,false,pd)||start!=low||!pm_read(f,start,local,4)||xx_rt_memcmp(local,"PK\3\4",4))goto done;
 for(cursor=directory,i=0;i<count;i++){uint8_t central[46];uint64_t length;if(carrier_stop(pd)||eocd-cursor<46||!pm_read(f,cursor,central,sizeof(central))||xx_rt_memcmp(central,"PK\1\2",4))goto done;length=46U+(uint64_t)xx_data_get_u16(central+28,2,0,false)+xx_data_get_u16(central+30,2,0,false)+xx_data_get_u16(central+32,2,0,false);if(length>(uint64_t)(eocd-cursor))goto done;cursor+=(int64_t)length;}
 if(cursor!=eocd)goto done;
 view=(sfx_carrier_view*)xx_mem_alloc(sizeof(*view));if(!view)goto done;sfx_carrier_view_init(view,f->device,f->base_address+start,size-start);view->patch_offset=eocd-start;view->patch_value=0x06054B50U;xx_zip_init(&r->inner,&view->device,0);initialized=true;
 if(!xx_zip_handle_base_info(&r->inner.format,pd)||r->inner.format.format_size!=size-start||r->inner.format.number_of_archive_records!=count||r->inner.directory_damaged)goto done;
 r->relative_view=view;view=NULL;r->inner_ready=true;ok=true;
done:
 if(!ok&&initialized)xx_zip_destroy(&r->inner);
 xx_mem_free(view);
 if(!ok)f->priv=(void*)&sfx_zip_resource_invalid;
 return ok?1:-1;
}
#endif
