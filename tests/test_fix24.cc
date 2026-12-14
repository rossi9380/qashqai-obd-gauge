// fix24 小智说话卡顿: 音频缓冲/预缓冲/任务优先级源码检查 + 抖动模型
#include <cstdio>
#include <string>
static int pass=0, fail=0;
#define CHECK(c,n) do{ if(c)pass++; else{fail++; printf("FAIL: %s\n",n);} }while(0)
static std::string readFile(const std::string&p){FILE*f=fopen(p.c_str(),"rb");if(!f)return"";std::string s;char b[8192];size_t n;while((n=fread(b,1,sizeof b,f))>0)s.append(b,n);fclose(f);return s;}
static bool has(const std::string&s,const char*t){return s.find(t)!=std::string::npos;}
int main(int argc,char**argv){
  std::string root = argc>1?argv[1]:"../xiaozhi/main";
  std::string h=readFile(root+"/audio/audio_service.h");
  std::string c=readFile(root+"/audio/audio_service.cc");
  CHECK(has(h,"MAX_PLAYBACK_TASKS_IN_QUEUE 8"),"playback queue 8 (480ms)");
  CHECK(has(h,"3000 / OPUS_FRAME_DURATION_MS"),"decode jitter buffer 3s");
  CHECK(has(h,"PLAYBACK_PREBUFFER_PACKETS 10"),"prebuffer 10 packets ~600ms");
  CHECK(has(c,"playback_primed_"),"prebuffer gate present");
  CHECK(has(c,"\"audio_output\", 2048 * 2, this, 7"),"audio_output prio7 > gauge5");
  CHECK(has(c,"\"opus_codec\", 2048 * 12, this, 6"),"opus prio6 > gauge5");
  // 抖动模型: 60ms/帧, 网络每700ms来一簇5帧(300ms音频)
  // 旧: 立即播, 每簇后空等400ms -> 卡顿; 新: 预缓冲600ms后播, 3s缓冲吸收
  auto simulate=[&](int prebuffer_ms,int buf_ms){
    int playhead=-1, buffered=0, gaps=0, t=0;
    for(t=0;t<10000;t+=60){
      if(t%700==0) buffered+=300;
      if(buffered>buf_ms) buffered=buf_ms;
      if(playhead<0 && buffered>=prebuffer_ms) playhead=0;
      if(playhead>=0){ if(buffered>=60) buffered-=60; else gaps++; }
    }
    return gaps;
  };
  CHECK(simulate(0,1200)>10,"old immediate-start stutters under clumpy network");
  CHECK(simulate(600,3000)<simulate(0,1200),"prebuffer+jitter buffer reduces gaps");
  // 语音切页不拉回
  std::string b=readFile(root+"/boards/es3n28p-gauge/gauge_bridge.cc");  // P1-03: 由 root 参数派生, 不写死 ../xiaozhi
  std::string m=readFile(root+"/boards/es3n28p-gauge/gauge/main.cpp");
  CHECK(has(b,"prev == GaugeChatState::Idle) wakeFeedbackPending_"),"only true wake pulls xiaozhi page");
  CHECK(has(b,"userPageOverride_ = (page != PAGE_XIAOZHI)"),"voice switch sets page override");
  CHECK(has(b,"userPageOverride_ = false;  // fix24: 对话结束"),"idle clears override");
  CHECK(has(m,"!GaugeBridge::GetInstance().UserPageOverride()"),"main loop respects override");
  for (const char* f : {"load_pct","throttle_pct","intake_temp_c","maf_g_s","runtime_s","timing_deg","pedal_pct","stft_pct","ltft_pct","o2_b2_v","gear","door_fl_open","blinker_left","headlight","gps_sats_in_view","gps_sats_used","gps_snr_max","gps_lat","gps_course_deg","page_name","clock_source"})
    CHECK(has(b,f),f);
  CHECK(has(b,"pidValidMask"),"pid freshness mask");
  printf("test_fix24: %d pass, %d fail\n",pass,fail);
  return fail?1:0;
}
