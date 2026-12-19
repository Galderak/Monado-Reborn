// Private batch interface for the Ultra worker. RGB8 in, 4x RGB8 out.
// The Vulkan network stays alive for the batch. No intermediate PNG codecs.
#include "realesrgan.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#ifndef _WIN32
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif

static bool process(RealESRGAN& gpu, const std::string& src, const std::string& dst) {
    std::ifstream in(src, std::ios::binary);
    int w,h,maxval;
    std::string magic;
    if (!(in >> magic >> w >> h >> maxval) || magic != "P6" || maxval != 255 ||
        in.get() != '\n' || w < 1 || h < 1 || w > 16384 || h > 16384 || w*h > 32000000)
        return false;
    ncnn::Mat rgb(w,h,(size_t)3,3);
    if (rgb.empty() || !in.read((char*)rgb.data,(size_t)w*h*3)) return false;
    const auto header = "P6\n"+std::to_string(w*4)+" "+std::to_string(h*4)+"\n255\n";
#ifdef _WIN32
    ncnn::Mat output(w*4,h*4,(size_t)3,3);
    if (output.empty() || gpu.process(rgb,output)) return false;
    std::ofstream out(dst, std::ios::binary);
    out << header;
    out.write((const char*)output.data,(size_t)w*h*48);
    out.close();
    return bool(out);
#else
    const size_t size = header.size()+(size_t)w*h*48;
    int fd = open(dst.c_str(), O_CREAT|O_EXCL|O_RDWR, 0600);
    if (fd < 0) return false;
    bool ok = false;
    if (!posix_fallocate(fd,0,size)) {
        auto buf = (char*)mmap(nullptr,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
        if (buf != MAP_FAILED) {
            header.copy(buf,header.size());
            ncnn::Mat output(w*4,h*4,(void*)(buf+header.size()),(size_t)3,3);
            ok = gpu.process(rgb,output) == 0;
            munmap(buf,size);
        }
    }
    close(fd);
    if (!ok) unlink(dst.c_str());
    return ok;
#endif
}

int main(int argc, char** argv) {
    ncnn::create_gpu_instance();
    const int devices = ncnn::get_gpu_count();
    if (argc == 2 && std::string(argv[1]) == "--list") {
        for (int i=0; i<devices; ++i)
            printf("%d %s\n", i, ncnn::get_gpu_info(i).device_name());
        ncnn::destroy_gpu_instance();
        return devices ? 0 : 3;
    }
    if (argc != 6) return 2;
    int index = ncnn::get_default_gpu_index();
    if (const char* id = getenv("XCDE_ULTRA_GPU")) {
        char* end;
        long choice = strtol(id, &end, 10);
        if (!*id || *end || choice < 0 || choice >= devices) return 3;
        index = (int)choice;
    }
    if (index < 0 || index >= devices) return 3;
    fprintf(stderr, "Ultra GPU %d %s\n", index, ncnn::get_gpu_info(index).device_name());
    const std::string prefix = argv[1];
    const int tile = atoi(argv[2]), count = atoi(argv[5]);
    if ((tile != 200 && tile != 256 && tile != 288) || count < 1 || count > 10000) return 2;
    if (!std::ifstream(prefix+".param") || !std::ifstream(prefix+".bin")) return 4;
    int status = 0;
    {
        RealESRGAN gpu(index);
        gpu.scale = 4;
        gpu.prepadding = 10;
        gpu.tilesize = tile;
        if (gpu.load(prefix+".param",prefix+".bin")) return 4;
        for (int i=0;i<count;++i) {
            char name[32];
            snprintf(name,sizeof name,"/%05d.ppm",i);
            std::string src = argv[3]+std::string(name), dst = argv[4]+std::string(name);
            if (!process(gpu,src,dst)) { status = 5; break; }
            printf("%s -> %s done\n",src.c_str(),dst.c_str());
            fflush(stdout);
        }
    }
    ncnn::destroy_gpu_instance();
    return status;
}
