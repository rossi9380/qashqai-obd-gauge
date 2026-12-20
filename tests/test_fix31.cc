// fix31: 关唤醒词/按钮后台对话不切页/暖车静默+OR条件 (源码检查+纯逻辑)
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
static int g_pass=0,g_fail=0;
#define CHECK(c,m) do{if(c)g_pass++;else{g_fail++;printf("FAIL %s\n",m);}}while(0)
static std::string slurp(const std::string&p){std::ifstream f(p);std::stringstream s;s<<f.rdbuf();return s.str();}
static bool has(const std::string&s,const char*x){return s.find(x)!=std::string::npos;}
static bool warmDone(bool valid,float coolant,long runMs){
  return (valid&&coolant>=60)||runMs>=120000;}
int main(int argc,char**argv){
  std::string board=argc>1?argv[1]:"";
  std::string cfg=slurp(board+"/config.json");
  std::string bridge=slurp(board+"/gauge_bridge.cc");
  std::string main=slurp(board+"/gauge/main.cpp");
  std::string drive=slurp(board+"/gauge/drive_ext.cpp");
  std::string ui=slurp(board+"/gauge/ui.cpp");
  CHECK(has(cfg,"CONFIG_WAKE_WORD_DISABLED=y"),"wake disabled");
  CHECK(!has(cfg,"USE_CUSTOM_WAKE_WORD"),"no custom wake");
  CHECK(has(bridge,"background listening, page unchanged"),"button bg");
  CHECK(!has(bridge,"enter page 10, start listening"),"no enter page");
  CHECK(has(main,">= 120000"),"warm 2min");
  CHECK(has(main,"coolant >= 60"),"warm 60");
  CHECK(!has(drive,"Speak(\"暖车完成\")"),"warm silent");
  CHECK(has(ui,"我在听"),"listening banner");
  CHECK(warmDone(true,60,0),"or coolant");
  CHECK(warmDone(true,30,120000),"or time");
  CHECK(!warmDone(true,30,119999),"not yet");
  CHECK(!warmDone(false,90,60000),"invalid coolant no");
  printf("test_fix31 %d pass %d fail\n",g_pass,g_fail);
  return g_fail?1:0;
}
