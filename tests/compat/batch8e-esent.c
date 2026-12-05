#include "../../guest/esent/jet.h"
#define DECL(ret,name,args) __declspec(dllimport) ret WINAPI name args
DECL(JET_ERR,JetCreateInstanceW,(JET_INSTANCE*,LPCWSTR));DECL(JET_ERR,JetInit,(JET_INSTANCE*));DECL(JET_ERR,JetBeginSessionW,(JET_INSTANCE,JET_SESID*,LPCWSTR,LPCWSTR));
DECL(JET_ERR,JetCreateDatabaseW,(JET_SESID,LPCWSTR,LPCWSTR,JET_DBID*,JET_GRBIT));DECL(JET_ERR,JetCreateTableW,(JET_SESID,JET_DBID,LPCWSTR,ULONG,ULONG,JET_TABLEID*));
DECL(JET_ERR,JetAddColumnW,(JET_SESID,JET_TABLEID,LPCWSTR,const JET_COLUMNDEF*,const void*,ULONG,JET_COLUMNID*));
DECL(JET_ERR,JetPrepareUpdate,(JET_SESID,JET_TABLEID,ULONG));DECL(JET_ERR,JetUpdate,(JET_SESID,JET_TABLEID,void*,ULONG,ULONG*));
DECL(JET_ERR,JetRetrieveColumn,(JET_SESID,JET_TABLEID,JET_COLUMNID,void*,ULONG,ULONG*,JET_GRBIT,void*));DECL(JET_ERR,JetBeginTransaction,(JET_SESID));DECL(JET_ERR,JetCommitTransaction,(JET_SESID,JET_GRBIT));
DECL(JET_ERR,JetMove,(JET_SESID,JET_TABLEID,LONG,JET_GRBIT));DECL(JET_ERR,JetCloseTable,(JET_SESID,JET_TABLEID));DECL(JET_ERR,JetCloseDatabase,(JET_SESID,JET_DBID,JET_GRBIT));DECL(JET_ERR,JetEndSession,(JET_SESID,JET_GRBIT));DECL(JET_ERR,JetTerm,(JET_INSTANCE));
DECL(JET_ERR,JetOpenDatabaseW,(JET_SESID,LPCWSTR,LPCWSTR,JET_DBID*,JET_GRBIT));DECL(JET_ERR,JetAttachDatabaseW,(JET_SESID,LPCWSTR,JET_GRBIT));DECL(JET_ERR,JetOpenTableW,(JET_SESID,JET_DBID,LPCWSTR,const void*,ULONG,JET_GRBIT,JET_TABLEID*));
static unsigned failures;
static void check(BOOL ok,const char *s){DWORD w;WriteFile(GetStdHandle((DWORD)-11),ok?"PASS ":"FAIL ",5,&w,0);WriteFile(GetStdHandle((DWORD)-11),s,lstrlenA(s),&w,0);WriteFile(GetStdHandle((DWORD)-11),"\r\n",2,&w,0);failures+=!ok;}
void mainCRTStartup(void){
 WCHAR path[MAX_PATH];GetTempPathW(MAX_PATH,path);lstrcatW(path,L"batch8-autoinc.edb");DeleteFileW(path);
 JET_INSTANCE inst=0;JET_SESID ses=0;JET_DBID db=0;JET_TABLEID table=0;JET_COLUMNID col=0;
 check(JetCreateInstanceW(&inst,L"batch8")==0&&JetInit(&inst)==0&&JetBeginSessionW(inst,&ses,0,0)==0,"ESENT session");
 check(JetCreateDatabaseW(ses,path,0,&db,0)==0&&JetCreateTableW(ses,db,L"values",1,100,&table)==0,"database and table");
 JET_COLUMNDEF def={.cbStruct=sizeof(def),.coltyp=JET_coltypLongLong,.grbit=JET_bitColumnAutoincrement};
 JET_ERR err=JetAddColumnW(ses,table,L"id",&def,0,0,&col);check(err==0,"LongLong autoincrement column");
 if(err==0){
  check(JetBeginTransaction(ses)==0,"begin transaction");
  for(unsigned i=1;i<=3;i++){
   check(JetPrepareUpdate(ses,table,JET_prepInsert)==0,"prepare insert");ULONGLONG v=~0ull;ULONG got=0;
   err=JetRetrieveColumn(ses,table,col,&v,sizeof(v),&got,JET_bitRetrieveCopy,0);check(err==0&&got==8&&v==i,"autoincrement full 64-bit value");check(JetUpdate(ses,table,0,0,0)==0,"insert row");
  }
  check(JetCommitTransaction(ses,JET_bitCommitLazyFlush)==0,"lazy commit");
  check(JetCommitTransaction(ses,JET_bitWaitLastLevel0Commit)==0,"wait outside transaction persists lazy data");
  check(JetCommitTransaction(ses,JET_bitWaitAllLevel0Commit)==0,"wait all commits");
 }
 check(JetCommitTransaction(ses,0)==JET_errNotInTransaction,"ordinary zero-level commit rejected");
 JetCloseTable(ses,table);JetCloseDatabase(ses,db,0);JetEndSession(ses,0);JetTerm(inst);
 if(err==0){
  inst=0;check(JetCreateInstanceW(&inst,L"batch8-reopen")==0&&JetInit(&inst)==0&&JetBeginSessionW(inst,&ses,0,0)==0,"new instance");
  check(JetAttachDatabaseW(ses,path,0)==0&&JetOpenDatabaseW(ses,path,0,&db,0)==0&&JetOpenTableW(ses,db,L"values",0,0,0,&table)==0,"reopen persisted database");
  check(JetMove(ses,table,(LONG)JET_MoveFirst,0)==0,"first persisted row");ULONGLONG v=~0ull;ULONG got=0;check(JetRetrieveColumn(ses,table,col,&v,sizeof(v),&got,0,0)==0&&got==8&&v==1,"64-bit value survives reopen");
  JetCloseTable(ses,table);JetCloseDatabase(ses,db,0);JetEndSession(ses,0);JetTerm(inst);
 }
 DeleteFileW(path);check(!failures,"REGRESSION PASS");ExitProcess(!!failures);
}
