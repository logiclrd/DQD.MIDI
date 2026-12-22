#include <dlfcn.h>
#include <cstdio>
int main(int argc,char** argv){
    if(argc!=2)return 1;
    auto* image=dlopen(argv[1],RTLD_LOCAL|RTLD_NOW);
    if(!image){std::fprintf(stderr,"%s\n",dlerror());return 1;}
    auto* address=dlsym(image,"cross_process_history");
    if(!address)return 1;
    auto run=reinterpret_cast<int(*)(const void*)>(address);
    auto rc=run(address);
    dlclose(image);
    return rc;
}
