#pragma once
#include <Arduino.h>

String getWeatherCodeDescription(int code);
bool hasValidWeatherData();
bool shouldRefreshWeather(uint32_t maxAgeMs = 600000UL);
void invalidateWeatherCache();
bool fetchWeather();
bool fetchWeatherAsync();
bool isWeatherFetchRunning();
bool hasWeatherFetchError();
float getWeatherFeelsLike();
float getWeatherDailyMin();
float getWeatherDailyMax();
int getWeatherRainChance();
String getWeatherAdvice();
