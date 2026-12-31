#pragma once
#include <Arduino.h>

String getWeatherCodeDescription(int code);
bool hasValidWeatherData();
bool hasDisplayWeatherData();
bool shouldRefreshWeather(uint32_t maxAgeMs = 600000UL);
void invalidateWeatherCache();
void resetWeatherRetryState();
void loadWeatherCacheFromNvs();
int getWeatherCacheAgeMinutes();
bool fetchWeather();
bool fetchWeatherForCity(const String &cityQuery, String &outCityName,
                         float &outTemp, String &outDesc);
bool fetchWeatherAsync();
bool isWeatherFetchRunning();
void setWeatherBootFetchPending(bool pending);
bool isWeatherBootFetchPending();
bool hasWeatherFetchError();
float getWeatherFeelsLike();
float getWeatherDailyMin();
float getWeatherDailyMax();
int getWeatherRainChance();
String getWeatherAdvice();
bool weatherStateLock(uint32_t waitMs = 20);
void weatherStateUnlock();
