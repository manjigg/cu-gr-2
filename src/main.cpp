#include "global.h"
#include "obj/Design.h"
#include "gr/GlobalRouter.h"
#ifdef CUGR_NATIVE_3D
#include "native/JdagRouter.h"
#include "native/MultiDieDesign.h"
#endif

int main(int argc, char* argv[]) {
    try {
        logeol(2);
        log() << "GLOBAL ROUTER CUGR" << std::endl;
        logeol(2);
        Parameters parameters(argc, argv);

        if (!parameters.native_design.empty()) {
#ifdef CUGR_NATIVE_3D
            if (parameters.out_file.empty())
                throw std::invalid_argument("Specify -output for native F2F-JDAG routing");
            native3d::MultiDieDesign model(parameters, parameters.native_design);
            return native3d::routeF2fJdag(model, parameters.out_file);
#else
            throw std::runtime_error("Native 3D support is disabled in this build");
#endif
        }

        // Original single-die CUGR flow.
        Design design(parameters);
        GlobalRouter globalRouter(design, parameters);
        globalRouter.route();
        globalRouter.write();

        logeol();
        log() << "Terminated." << std::endl;
        loghline();
        logmem();
        logeol();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
