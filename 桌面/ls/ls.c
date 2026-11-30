#include <stdio.h>    
#include <stdlib.h>  
#include <dirent.h>   
#include <string.h>   
#include <sys/stat.h>  
#include <unistd.h>    
#include <time.h>      
#include <errno.h>     
#include <pwd.h>          
#include <grp.h>          
#include <limits.h>       
#include <sys/sysmacros.h> 
#include <getopt.h>          // getopt_long：支持 --color=always 这类长选项


#define SIX_MONTHS (31556952 / 2)  
enum sort_key { SORT_NAME, SORT_TIME };  // SORT_TIME 对应 -t

struct ls_options {  
    int all;          // -a
    int inode;        // -i
    int long_fmt;     // -l
    int blocks;       // -s
    int recursive;    // -R
    int reverse;      // -r
    enum sort_key sort; // -t
    int color;          // --color：0=auto（默认），1=always，2=never
};  

struct file_info { 
    char *name;       
    struct stat st;   
}; 

struct operand_list { 
    struct file_info *items; // 存所有操作数的数组，调用方负责 free
    int count;               // 成功 lstat 的条数
    int total;               // 命令行上一共给了几个操作数
    int errors;              // lstat 失败的个数
};  

static void uid_to_name(uid_t uid, char *buf, size_t size) {  
    struct passwd *pw = getpwuid(uid);   
    if (pw != NULL) 
        snprintf(buf, size, "%s", pw->pw_name); 
    else 
        snprintf(buf, size, "%u", (unsigned)uid); 
}  


static void gid_to_name(gid_t gid, char *buf, size_t size) {  
    struct group *gr = getgrgid(gid);    
    if (gr != NULL)  
        snprintf(buf, size, "%s", gr->gr_name); 
    else  
        snprintf(buf, size, "%u", (unsigned)gid);
} 


static void size_to_str(const struct stat *st, char *buf, size_t size) { 
    if (S_ISCHR(st->st_mode) || S_ISBLK(st->st_mode))  
        snprintf(buf, size, "%u, %u", major(st->st_rdev), minor(st->st_rdev));  
    else  
        snprintf(buf, size, "%ld", (long)st->st_size);  
}  

struct col_widths {  
    int inode;   
    int blocks;  
    int nlink;   
    int owner;   
    int group;   
    int size;    
}; 


static struct col_widths compute_widths(const struct file_info *files, int count,  
                                        const struct ls_options *opt) {  
    struct col_widths w = {0};   
    char buf[256];               
    for (int i = 0; i < count; i++) {
        const struct stat *st = &files[i].st; 
        int n; // snprintf 的返回值，正好就是字符串长度
        if (opt->inode) {
            n = snprintf(buf, sizeof buf, "%lu", (unsigned long)st->st_ino);  
            if (n > w.inode) w.inode = n; 
        }  
        if (opt->blocks) {
            n = snprintf(buf, sizeof buf, "%lu",  (unsigned long)((st->st_blocks + 1) / 2));  
            if (n > w.blocks) w.blocks = n;  
        }  
        n = snprintf(buf, sizeof buf, "%lu", (unsigned long)st->st_nlink); 
        if (n > w.nlink) w.nlink = n; 
        uid_to_name(st->st_uid, buf, sizeof buf);  
        n = (int)strlen(buf); 
        if (n > w.owner) w.owner = n; 
        gid_to_name(st->st_gid, buf, sizeof buf);  
        n = (int)strlen(buf);  
        if (n > w.group) w.group = n; 
        size_to_str(st, buf, sizeof buf);  
        n = (int)strlen(buf);  
        if (n > w.size) w.size = n;  
    }  
    return w; 
}  

void mode_to_str(mode_t mode, char *buf) {  // 输入 st_mode，输出 11 字节字符串
    if (S_ISDIR(mode))  // 目录
        buf[0] = 'd';            
    else if (S_ISLNK(mode))  // 符号链接
        buf[0] = 'l';            
    else if (S_ISCHR(mode))  // 字符设备
        buf[0] = 'c';           
    else if (S_ISBLK(mode))  // 块设备
        buf[0] = 'b';          
    else if (S_ISFIFO(mode))  // 管道文件
        buf[0] = 'p';          
    else if (S_ISSOCK(mode))  // socket 文件
        buf[0] = 's';         
    else  
        buf[0] = '-';           
    const char *perms = "rwxrwxrwx";  
    for (int i = 0; i < 9; i++) { 
        if (mode & (1 << (8 - i))) // 这一位是 1，说明有这个权限
            buf[1 + i] = perms[i];  
        else  
            buf[1 + i] = '-';     
    } 
    // 有执行位显示小写 ，没有执行位显示大写 
    if (mode & S_ISUID)  
        buf[3] = (mode & S_IXUSR) ? 's' : 'S';  
    if (mode & S_ISGID)   
        buf[6] = (mode & S_IXGRP) ? 's' : 'S';  
    if (mode & S_ISVTX)  
        buf[9] = (mode & S_IXOTH) ? 't' : 'T';  
    buf[10] = '\0'; 
} 

// ==== 颜色（ANSI 转义序列） ====
// 终端颜色用 ANSI 转义序列表示，格式是：ESC [ 参数 m
// ESC 写成 \033（八进制），参数用分号分隔：
//   01 表示加粗，34 表示蓝色，36 表示青色，32 表示绿色，31 表示红色……
#define COLOR_RESET "\033[0m"  // 复位码

static const char *color_for_mode(mode_t mode) {  
    if (S_ISDIR(mode))  
        return "\033[01;34m";              // 目录：亮蓝
    if (S_ISLNK(mode))  
        return "\033[01;36m";              // 符号链接：亮青
    if (S_ISFIFO(mode))  
        return "\033[33m";                 // 命名管道：黄
    if (S_ISSOCK(mode))  
        return "\033[01;35m";              // 套接字：红
    if (S_ISBLK(mode) || S_ISCHR(mode)) 
        return "\033[01;33m";              // 设备文件：黄
    if (S_ISREG(mode) && (mode & 0111))  
        return "\033[01;32m";              // 可执行文件：绿
    return "";                             // 普通文件：默认颜色
}  

int compare_name(const void *a, const void *b) {  
    struct file_info *filesA = (struct file_info *)a; 
    struct file_info *filesB = (struct file_info *)b;  
    return strcmp(filesA->name, filesB->name); 
} 

int compare_mtime(const void *a, const void *b) {
    struct file_info *filesA = (struct file_info *)a;  
    struct file_info *filesB = (struct file_info *)b; 
    if (filesA->st.st_mtim.tv_sec < filesB->st.st_mtim.tv_sec) 
        return 1; 
    if (filesA->st.st_mtim.tv_sec > filesB->st.st_mtim.tv_sec)
        return -1; 
    if (filesA->st.st_mtim.tv_nsec < filesB->st.st_mtim.tv_nsec)  
        return 1;  
    if (filesA->st.st_mtim.tv_nsec > filesB->st.st_mtim.tv_nsec)
        return -1; 
    return 0; 
}  

static void reverse_files(struct file_info *files, int count) {
    for (int i = 0; i < count / 2; i++) {  
        struct file_info temp = files[i];  
        files[i] = files[count - 1 - i];  
        files[count - 1 - i] = temp; 
    } 
}  

void do_print(struct file_info *files, int count, const struct ls_options *opt,  
              const char *base) {
    struct col_widths w = compute_widths(files, count, opt); 
    time_t now = time(NULL); 
    // 颜色策略：always 强制上色，never 强制不上色，auto 只在终端上色
    int use_color;
    if (opt->color == 1)
        use_color = 1;
    else if (opt->color == 2)
        use_color = 0;
    else
        use_color = isatty(STDOUT_FILENO);
    for (int i = 0; i < count; i++) {
        struct stat *st = &files[i].st;  
        if (opt->inode) {
            printf("%*lu ", w.inode, (unsigned long)st->st_ino); 
        }  
        if (opt->blocks) {
            printf("%*lu ", w.blocks,  
                (unsigned long)((st->st_blocks + 1) / 2)); 
        } 
        if (opt->long_fmt) {
            char mode_buf[11];                
            mode_to_str(st->st_mode, mode_buf);  
            char owner[256], group[256], size_buf[256]; 
            uid_to_name(st->st_uid, owner, sizeof owner);   
            gid_to_name(st->st_gid, group, sizeof group);  
            size_to_str(st, size_buf, sizeof size_buf);     
            char time_buf[64];  
            struct tm *tm_info = localtime(&st->st_mtime);  
            if (st->st_mtime > now + 3600 || now - st->st_mtime > SIX_MONTHS)  
                strftime(time_buf, sizeof time_buf, "%b %e  %Y", tm_info);  
            else  
                strftime(time_buf, sizeof time_buf, "%b %e %H:%M", tm_info);  
            printf("%s %*lu %-*s %-*s %*s %s ", 
                    mode_buf,  
                    w.nlink, (unsigned long)st->st_nlink,  
                    w.owner, owner,  
                    w.group, group,  
                    w.size, size_buf, 
                    time_buf);  
        }  
        const char *color = use_color ? color_for_mode(st->st_mode) : ""; 
        if (color[0] != '\0') 
            printf("%s%s%s", color, files[i].name, COLOR_RESET);
        else  
            printf("%s", files[i].name);  
        if (opt->long_fmt && S_ISLNK(st->st_mode)) {
            char link_path[PATH_MAX];  
            if (base != NULL)
                snprintf(link_path, sizeof link_path, "%s/%s", base, files[i].name); 
            else              
                snprintf(link_path, sizeof link_path, "%s", files[i].name);  
            char target[PATH_MAX]; 
            ssize_t n = readlink(link_path, target, sizeof target - 1); 
            if (n >= 0) {
                target[n] = '\0'; 
                const char *target_color = ""; 
                if (use_color) {
                    struct stat target_st;  
                    if (stat(link_path, &target_st) == 0)  
                        target_color = color_for_mode(target_st.st_mode);  
                    else  
                        target_color = "\033[01;31m"; 
                }  
                if (target_color[0] != '\0') 
                    printf(" -> %s%s%s", target_color, target, COLOR_RESET);  
                else  
                    printf(" -> %s", target);  
            }  
        }  
        printf("\n");
    } 
}  

int list_dir(const char *path, int depth, const struct ls_options *opt, 
                int show_header, int blank_before) {
    DIR *dp = opendir(path);
    if (dp == NULL) {
        fprintf(stderr, "%s: cannot open directory '%s': %s\n", 
                "ls", path, strerror(errno));  
        return (depth == 0) ? 2 : 1;  
    } 
    if (show_header) {
        if (blank_before)
            printf("\n");  
        printf("%s:\n", path); 
    }  
    int status = 0;          
    struct file_info *files; 
    int count = 0;         
    int capacity = 64;       
    struct dirent *entry;    
    files = malloc(capacity * sizeof(struct file_info)); 
    if (files == NULL) {
        perror("malloc");  
        closedir(dp);  
        return 1; 
    } 
    while ((entry = readdir(dp)) != NULL) {
        if (opt->all == 0 && entry->d_name[0] == '.')  
            continue;  
        if (count == capacity) {
            capacity *= 2; 
            struct file_info *temp = realloc(files, capacity * sizeof(struct file_info)); 
            if (temp == NULL) {
                perror("realloc");  
                closedir(dp); 
                return 1;  
            } 
            files = temp;  
        } 
        files[count].name = strdup(entry->d_name); 
        if (files[count].name == NULL) {
            perror("strdup"); 
            status = 1; 
            break;  
        }  
        char full_path[PATH_MAX]; 
        snprintf(full_path, sizeof(full_path), "%s/%s", path, entry->d_name); 
        if (lstat(full_path, &files[count].st) != 0) {
            free(files[count].name); 
            continue;  
        }  
        count++;  
    }  
    closedir(dp); 
    if (opt->sort == SORT_TIME) 
        qsort(files, count, sizeof(struct file_info), compare_mtime);  
    else  
        qsort(files, count, sizeof(struct file_info), compare_name); 
    if (opt->reverse)  
        reverse_files(files, count); 
    if (opt->blocks || opt->long_fmt) {
        unsigned long total = 0; 
        for (int i = 0; i < count; i++) {
            total += (unsigned long)files[i].st.st_blocks;
        }  
        printf("total %lu\n", (total + 1) / 2); 
    } 
    do_print(files, count, opt, path); 
    for (int i = 0; i < count; i++) {
        if (opt->recursive) {
            if (S_ISDIR(files[i].st.st_mode) 
                &&(strcmp(files[i].name, ".") != 0) 
                &&(strcmp(files[i].name, "..") != 0)) {
                char full_path[PATH_MAX];  
                snprintf(full_path, sizeof(full_path), "%s/%s", path, files[i].name);  
                int rc = list_dir(full_path, depth + 1, opt, 1, 1);  
                if (rc > status)
                    status = rc; 
            }  
        }  
        free(files[i].name);
    } 
    free(files); 
    return status;
} 
static struct operand_list build_operand_list(char **argv, int argc, int optind, 
                                              const struct ls_options *opt) {
    struct operand_list list = {0}; 
    int noperands = argc - optind;  
    list.total = (noperands > 0) ? noperands : 1;  
    list.items = calloc(list.total, sizeof(struct file_info));
    if (list.items == NULL)  
        return list; 
    for (int i = 0; i < list.total; i++) {
        const char *path = (noperands > 0) ? argv[optind + i] : "."; 
        struct stat st_entry, st_target; 
        if (lstat(path, &st_entry) != 0) {
            fprintf(stderr, "%s: cannot access '%s': %s\n",  
                    "ls", path, strerror(errno));  
            list.errors++;  
            continue; 
        }  
        int list_contents = S_ISDIR(st_entry.st_mode);  
        if (!list_contents 
            && S_ISLNK(st_entry.st_mode) 
            && !opt->long_fmt) {
            if (stat(path, &st_target) == 0 && S_ISDIR(st_target.st_mode))  
                list_contents = 1;  
        }  
        list.items[list.count].name = (char *)path; 
        list.items[list.count].st = (list_contents && S_ISLNK(st_entry.st_mode)) ? st_target : st_entry;  
        list.count++;  
    } 
    return list;  
}  
int main(int argc, char *argv[]) {
    struct ls_options opt = {0}; 
    int c; 
    static struct option long_options[] = {
        {"color", optional_argument, NULL, 1000},  // --color[=always|never|auto]
        {NULL, 0, NULL, 0}
    };
    while ((c = getopt_long(argc, argv, "ailRrst", long_options, NULL)) != -1) {
        switch (c) {
            case 'a': opt.all = 1; break;          // -a
            case 'i': opt.inode = 1; break;        // -i
            case 'l': opt.long_fmt = 1; break;     // -l
            case 'R': opt.recursive = 1; break;    // -R
            case 'r': opt.reverse = 1; break;      // -r
            case 's': opt.blocks = 1; break;       // -s
            case 't': opt.sort = SORT_TIME; break; // -t
            case 1000:  // --color
                if (optarg == NULL || strcmp(optarg, "always") == 0)
                    opt.color = 1;
                else if (strcmp(optarg, "never") == 0)
                    opt.color = 2;
                else if (strcmp(optarg, "auto") == 0)
                    opt.color = 0;
                else {
                    fprintf(stderr, "ls: invalid argument '%s' for '--color'\n", optarg);
                    return 2;
                }
                break;
            default: 
                return 2; 
        }  
    }  
    struct operand_list list = build_operand_list(argv, argc, optind, &opt);  
    if (list.items == NULL) {
        perror("calloc");  
        return 1;  
    }  
    int header = (list.total > 1 || opt.recursive); 
    int printed = 0; 
    int status = (list.errors > 0) ? 2 : 0; 
    if (opt.sort == SORT_TIME)  
        qsort(list.items, list.count, sizeof(struct file_info), compare_mtime);  
    else 
        qsort(list.items, list.count, sizeof(struct file_info), compare_name);  
    if (opt.reverse)  
        reverse_files(list.items, list.count);  
    for (int i = 0; i < list.count; i++) {
        if (!S_ISDIR(list.items[i].st.st_mode)) {
            do_print(&list.items[i], 1, &opt, NULL); 
            printed = 1;  
        } 
    }  
    for (int i = 0; i < list.count; i++) {
        if (S_ISDIR(list.items[i].st.st_mode)) {
            int rc = list_dir(list.items[i].name, 0, &opt, header, printed); 
            if (rc > status)  
                status = rc; 
            printed = 1;  
        }  
    }  
    free(list.items); 
    return status;    // 0 表示正常，1 表示子目录有问题，2 表示命令行参数有问题
}  
