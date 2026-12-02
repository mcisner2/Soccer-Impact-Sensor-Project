// gps_parser_host_test.cpp
// NMEA parser checks on a laptop:  g++ -std=c++17 -Wall -Wextra -I. gpsParser.cpp tests/gps_parser_host_test.cpp -o gps_test && ./gps_test
// Sentences in the Adafruit Ultimate GPS (MTK3339) format; checksums made by buildSentence.
#include "gpsParser.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
int fails=0;
#define CHECK(c,m) do{ if(c) printf("ok:   %s\n",m); else {printf("FAIL: %s\n",m); fails++;} }while(0)
int main(){
  // real-format sentences (Adafruit Ultimate GPS / MTK3339 examples), checksums computed by buildSentence
  char s[100]; GpsFix f{};
  gpsParser::buildSentence("GPRMC,194509.000,A,4042.6142,N,07400.4168,W,2.03,221.11,160412,,,A", s, sizeof s);
  s[strcspn(s,"\r")]=0;
  CHECK(gpsParser::checksumOk(s), "checksum of a built sentence");
  CHECK(gpsParser::parseLine(s,f) && f.rmcValid, "RMC with fix A parses and is valid");
  CHECK(labs((long)f.lat1e7-407102367)<=1, "lat 4042.6142 N -> 40.7102367");
  CHECK(labs((long)f.lon1e7+740069467)<=1, "lon 07400.4168 W -> -74.0069467");
  CHECK(f.speedCms==104, "2.03 knots -> 104 cm/s");
  gpsParser::buildSentence("GPGGA,194509.000,4042.6142,N,07400.4168,W,1,08,1.19,7.3,M,-34.2,M,,", s, sizeof s); s[strcspn(s,"\r")]=0;
  bool r=gpsParser::parseLine(s,f);
  CHECK(!r && f.fixQuality==1 && f.satellites==8 && f.hdopX10==12, "GGA fills quality 1, 8 sats, HDOP 1.2 (returns false: not a new fix)");
  gpsParser::buildSentence("GNRMC,194510.000,V,,,,,0.00,0.00,160412,,,N", s, sizeof s); s[strcspn(s,"\r")]=0;
  CHECK(gpsParser::parseLine(s,f) && !f.rmcValid, "GN talker, no fix (V) -> not valid");
  char bad[]="$GPRMC,194509.000,A,4042.6142,N,07400.4168,W,2.03,221.11,160412,,,A*00";
  CHECK(!gpsParser::checksumOk(bad) && !gpsParser::parseLine(bad,f), "wrong checksum rejected");
  CHECK(!gpsParser::checksumOk("garbage at the wrong baud"), "line without $ and * rejected");
  gpsParser::buildSentence("GPGGA,000000.000,,,,,0,00,,,M,,M,,", s, sizeof s); s[strcspn(s,"\r")]=0;
  gpsParser::parseLine(s,f); CHECK(f.hdopX10==255 && f.satellites==0, "GGA with no fix: HDOP unknown (255), 0 sats");
  gpsParser::buildSentence("GPRMC,194509.000,A,3351.1234,S,15112.5678,E,0.00,0.00,160412,,,A", s, sizeof s); s[strcspn(s,"\r")]=0;
  gpsParser::parseLine(s,f); CHECK(f.lat1e7<0 && f.lon1e7>0, "southern/eastern hemisphere signs");
  printf(fails ? "SOME FAILED\n" : "ALL PASSED\n");
  return fails;
}
