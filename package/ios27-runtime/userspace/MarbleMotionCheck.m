// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only CoreMotion consumer. No fallback to board diagnostics.
#import <Foundation/Foundation.h>
#import <CoreMotion/CoreMotion.h>
#include <math.h>
#include <stdio.h>
#include <unistd.h>
static BOOL finite3(double x,double y,double z) {
    return isfinite(x) && isfinite(y) && isfinite(z);
}
int main(void) {
    @autoreleasepool {
        CMMotionManager *m=[CMMotionManager new];
        m.accelerometerUpdateInterval=0.02;
        m.gyroUpdateInterval=0.02;
        printf("CoreMotion available accel=%d gyro=%d deviceMotion=%d\n",
               m.accelerometerAvailable,m.gyroAvailable,m.deviceMotionAvailable);
        fflush(stdout);
        [m startAccelerometerUpdates];
        [m startGyroUpdates];
        unsigned na=0,ng=0;
        double ta=0,tg=0;
        for (unsigned i=0;i<500;i++) @autoreleasepool {
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
            CMAccelerometerData *a=m.accelerometerData;
            CMGyroData *g=m.gyroData;
            if (a && a.timestamp>ta) {
                CMAcceleration v=a.acceleration;
                if (finite3(v.x,v.y,v.z)) {
                    ta=a.timestamp;na++;
                    printf("accel %.9f %.7f %.7f %.7f\n",ta,v.x,v.y,v.z);
                }
            }
            if (g && g.timestamp>tg) {
                CMRotationRate v=g.rotationRate;
                if (finite3(v.x,v.y,v.z)) {
                    tg=g.timestamp;ng++;
                    printf("gyro %.9f %.7f %.7f %.7f\n",tg,v.x,v.y,v.z);
                }
            }
        }
        printf("CoreMotion fresh accel=%u gyro=%u active=%d,%d\n",na,ng,m.accelerometerActive,m.gyroActive);
        [m stopGyroUpdates];[m stopAccelerometerUpdates];
        return na>=10 && ng>=10 ? 0 : 2;
    }
}
