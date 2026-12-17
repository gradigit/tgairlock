#include <fcntl.h>
#include <simdjson.h>
#include <sqlite3.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <spawn.h>
#include <unistd.h>
#include <cassert>
#include <chrono>
#include <iostream>
using namespace std;
using Clock=chrono::steady_clock;
string request=R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"history","arguments":{"chat":7}}})" "\n";
string line(int fd){
 string s; char b[8192];
 do{auto n=read(fd,b,sizeof b);if(!n){assert(s.empty());return "";}assert(n>0);s.append(b,n);}while(s.back()!='\n');return s;
}
void put(int fd,string_view s){while(s.size()){auto n=write(fd,s.data(),s.size());assert(n>0);s.remove_prefix(n);}}
template<class F> void test(string label,int n,F f){
 vector<double> t;t.reserve(n);
 for(int i=-n/10;i<n;i++){if(label=="after10ms")usleep(10000);auto a=Clock::now();f();auto b=Clock::now();if(i>=0)t.push_back(chrono::duration<double,micro>(b-a).count());}
 sort(t.begin(),t.end());cout<<label<<" "<<n<<" "<<t[n/2]<<" "<<t[n*95/100]<<" "<<t[n*99/100]<<endl;
}
int main(int argc,char** argv){
 if(argc==2){put(atoi(argv[1]),request);return line(atoi(argv[1])).size()>2000?0:1;}
 sqlite3* db;assert(!sqlite3_open(":memory:",&db));
 assert(!sqlite3_exec(db,"create table m(id integer primary key,c int,t text);create index ix on m(c,id);with recursive x(i) as(values(1) union all select i+1 from x where i<100000) insert into m select i,i%100,printf('update %d %s %096d',i,case when i%113=0 then 'settlement' else 'ordinary' end,i) from x;create virtual table ft using fts5(t,scope);insert into ft(rowid,t,scope) select id,t,c from m;",0,0,0));
 simdjson::dom::parser p;
 auto run=[&](string sql,bool search){
 sqlite3_stmt* st;assert(!sqlite3_prepare_v2(db,sql.c_str(),-1,&st,0));
 auto handle=[&](string &s){
 auto d=p.parse(s).value();auto c=d["params"]["arguments"]["chat"].get_int64().value();
 assert(c==7 && d["params"]["name"].get_string().value()=="history");
 sqlite3_bind_int64(st,1,c);
 string out=R"({"jsonrpc":"2.0","id":1,"result":{"content":[)";out.reserve(4096);
 int rc;while((rc=sqlite3_step(st))==SQLITE_ROW){out+=R"({"type":"text","text":")";out+=(const char*)sqlite3_column_text(st,0);out+="\"},";}
 assert(rc==SQLITE_DONE && out.back()==',');out.pop_back();out+="]}}\n";sqlite3_reset(st);return out;};
 if(argc==3){int fd=atoi(argv[1]);for(;;){auto s=line(fd);if(s.empty())_exit(0);put(fd,handle(s));}}
 auto expected=handle(request);cout<<"bytes "<<expected.size()<<endl;
 test(search?"fts":"history",1000,[&]{assert(handle(request)==expected);});
 if(search){sqlite3_finalize(st);return;}
 int a[2],b[2],r[2];assert(!socketpair(AF_UNIX,SOCK_STREAM,0,a));assert(!pipe(b));assert(!pipe(r));
 pid_t server;string sf=to_string(a[1]);char flag[]="server";char* av[]={argv[0],sf.data(),flag,nullptr};char* e[]={nullptr};fcntl(a[0],F_SETFD,FD_CLOEXEC);fcntl(b[1],F_SETFD,FD_CLOEXEC);assert(!posix_spawn(&server,argv[0],nullptr,nullptr,av,e));fcntl(a[0],F_SETFD,0);
 close(a[1]);
 auto roundtrip=[&]{put(a[0],request);assert(line(a[0])==expected);};
 test("socket",10000,roundtrip);test("after10ms",100,roundtrip);
 auto relay=fork();assert(relay>=0);
 if(!relay){close(b[1]);for(;;){auto s=line(b[0]);if(s.empty())_exit(0);put(a[0],s);put(r[1],line(a[0]));}}
 close(b[0]);close(r[1]);
 test("pipe+socket",10000,[&]{put(b[1],request);assert(line(r[0])==expected);});
 close(b[1]);waitpid(relay,nullptr,0);close(r[0]);
 string fd=to_string(a[0]);char* args[]={argv[0],fd.data(),nullptr};char* env[]={nullptr};
 test("spawn+socket",300,[&]{pid_t pid;assert(!posix_spawn(&pid,argv[0],nullptr,nullptr,args,env));int status;assert(waitpid(pid,&status,0)==pid && status==0);});
 close(a[0]);waitpid(server,nullptr,0);sqlite3_finalize(st);};
 cout<<"case n p50_us p95_us p99_us"<<endl;
 run("select t from m where c=? order by id desc limit 20",false);
 run("select m.t from ft join m on m.id=ft.rowid where ft match 'settlement' and m.c=? limit 20",true);
 run("select m.t from ft join m on m.id=ft.rowid where ft match 't:settlement AND scope:7' and m.c=? limit 20",true);sqlite3_close(db);
}
