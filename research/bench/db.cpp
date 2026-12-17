#include <sqlite3.h>
#include <duckdb.h>
#include <algorithm>
#include <chrono>
#include <cassert>
#include <iostream>
#include <vector>
using namespace std;
int main(){
 sqlite3*s;duckdb_database d;duckdb_connection c;
 assert(!sqlite3_open("s.db",&s)&&!duckdb_open("d.db",&d)&&!duckdb_connect(d,&c));
 cout<<sqlite3_libversion()<<" "<<duckdb_library_version()<<endl;
 auto sql=[&](bool duck,string q){if(duck){duckdb_result r;auto err=duckdb_query(c,q.c_str(),&r);if(err)cerr<<duckdb_result_error(&r);assert(!err);duckdb_destroy_result(&r);}else assert(!sqlite3_exec(s,q.c_str(),0,0,0));};
 sql(false,"pragma journal_mode=wal");
 for(bool b:{false,true}){
 sql(b,"create table m(id bigint primary key,chat integer,body varchar,amount bigint)");
 sql(b,string("insert into m ")+(b?"":"with recursive seq(i) as (values(1) union all select i+1 from seq where i<300000) ")+"select i,i%1000,printf('message %096d',i),i%137 from "+(b?"range(1,300001) t(i)":"seq"));
 sql(b,b?"create index ix on m(chat)":"create index ix on m(chat,id)");
 sql(b,"analyze");}
 for(int j=0;j<3;j++)for(int k=0;k<3;k++){
 const char*q= k==0?"select body from m where id=?":k==1?"select body from m where chat=? order by id desc limit 20":"select sum(amount) from m where amount>?";
 vector<long long> baseline;
 for(bool b:{bool(j%2),!bool(j%2)}){
 sqlite3_stmt*st=nullptr;duckdb_prepared_statement ps=nullptr;
 if(b)assert(!duckdb_prepare(c,q,&ps));else assert(!sqlite3_prepare_v2(s,q,-1,&st,0));
 vector<double> t;vector<long long> hashes;
 int n=k==2?40:1000;
 for(int i=0;i<n+20;i++){
 int x=(i*7919)%(k==2?100:k?1000:300000)+(k==0);
 auto start=chrono::steady_clock::now();unsigned long long h=0;
 auto add=[&](const char*p){while(*p)h=h*31+*p++;};
 if(b){duckdb_result r;assert(!duckdb_bind_int64(ps,1,x)&&!duckdb_execute_prepared(ps,&r));
 for(size_t z=0;z<duckdb_row_count(&r);z++){if(k==2)h=duckdb_value_int64(&r,0,z);else{auto v=duckdb_value_varchar(&r,0,z);add(v);duckdb_free(v);}}duckdb_destroy_result(&r);}
 else{sqlite3_bind_int64(st,1,x);int rc;while((rc=sqlite3_step(st))==SQLITE_ROW){if(k==2)h=sqlite3_column_int64(st,0);else add((const char*)sqlite3_column_text(st,0));}assert(rc==SQLITE_DONE);sqlite3_reset(st);}
 auto end=chrono::steady_clock::now();if(i>=20)t.push_back(chrono::duration<double,micro>(end-start).count());hashes.push_back(h);}
 if(b)duckdb_destroy_prepare(&ps);else sqlite3_finalize(st);
 if(baseline.empty())baseline=hashes;else assert(hashes==baseline);
 sort(t.begin(),t.end());cout<<(b?"duck ":"sqlite ")<<k<<" "<<t[n/2]<<" "<<t[n*95/100]<<endl;
 }}
 duckdb_disconnect(&c);duckdb_close(&d);sqlite3_close(s);
}
