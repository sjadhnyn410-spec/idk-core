#import <Foundation/Foundation.h>
#include <unistd.h>
#include <pthread.h>
#include <stdio.h>
#include "IDK.h"

using namespace idk;

static void *worker(void *) {
    // the world graph only exists after the engine finished booting
    for (int boot = 0; boot < 60; boot++) {
        if (objects().ok && resolveWorld()) break;
        usleep(500 * 1000);
    }

    bool dumped = false;
    int rounds = 0;
    int nameFails = 0, objFails = 0, worldFails = 0;

    while (true) {
        rounds++;

        // the name scan walks ~35 MB; back off hard when it keeps missing
        if (!names().ok) {
            if (nameFails < 20) { resolveNames(); nameFails++; }
            usleep((useconds_t)(nameFails < 3 ? 250 : 2000) * 1000);
        }
        if (names().ok && !objects().ok && objFails < 20) { resolveObjects(); objFails++; }
        if (objects().ok && !graph().world && worldFails < 20) { resolveWorld(); worldFails++; }
        if (graph().world)          resolvePlayerChain();
        if (graph().persistent)     calibrateActors();

        // world can be swapped when a new match starts -> re-resolve
        static uint64_t lastWorld = 0;
        if (graph().world && graph().world != lastWorld) {
            lastWorld = graph().world;
            resolvePlayerChain();
            calibrateActors();
        }

        if (!dumped && graph().world && graph().actorCount > 0) {
            Camera cam;
            readCamera(cam);
            dumpReport();
            dumped = true;
            printf("[IDK] dump written: world=%p actors=%d cam=%d\n",
                   (void *)graph().world, graph().actorCount, cam.valid ? 1 : 0);
        }

        if (rounds == 3) startOverlay();     // give the engine a moment, then show the menu
        if (rounds > 3 && rounds % 600 == 0) dumpReport();

        usleep(250 * 1000);
    }
    return NULL;
}

__attribute__((constructor))
static void idk_core_init(void) {
    installProtection();          // hide ourselves before anything else runs

    if (![[NSBundle mainBundle].bundleIdentifier.lowercaseString containsString:@"shadowtracker"]) {
        // only act inside the game; harmless elsewhere but pointless
    }

    pthread_t th;
    if (pthread_create(&th, NULL, worker, NULL) == 0) pthread_detach(th);
}
