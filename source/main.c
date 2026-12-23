#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <3ds.h>
#include <fcntl.h>
#include <malloc.h>
#include <citro2d.h>
#include <curl/curl.h>
#include <time.h>
#include "exclusiveMode.h"
#include <3ds/services/httpc.h>
#include <3ds/services/frd.h>
#include <dirent.h>
#include <strings.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#define CWAV_DISABLE_CSND
#include "cwav.h"

#ifndef DEFAULT_IP
#define DEFAULT_IP "144.217.26.87"
#endif

#ifndef DEFAULT_PORT
#define DEFAULT_PORT "7070"
#endif

char serverIP[16] = DEFAULT_IP;
char serverPort[6] = DEFAULT_PORT;


void show_error(const char* errtext) {
    errorConf err;
    errorInit(&err, ERROR_TEXT, CFG_LANGUAGE_EN);
    errorText(&err, errtext);
    errorDisp(&err);
}

// Image loading
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

static u32 next_pow2(u32 n) {
    n--;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    n++;
    return n;
}

static u32 clamp(u32 n, u32 min, u32 max) {
    if (n < min) return min;
    if (n > max) return max;
    return n;
}

static u32 rgba_to_abgr(u32 px) {
    u8 r = (px >> 24) & 0xFF;
    u8 g = (px >> 16) & 0xFF;
    u8 b = (px >> 8) & 0xFF;
    u8 a = px & 0xFF;
    return (a << 24) | (b << 16) | (g << 8) | r;
}

int whatformat(const char *filename) {
    FILE *f = fopen(filename, "rb");
    if (!f) return 0;

    unsigned char header[8] = {0};
    fread(header, 1, 8, f);
    fclose(f);

    if (header[0] == 0x89 && header[1] == 'P' && header[2] == 'N'  && header[3] == 'G')
        return 1;

    if (header[0] == 'G' && header[1] == 'I' && header[2] == 'F' && header[3] == '8')
        return 2;

    return 0;
}
typedef struct {
    u32 *pixels;
    u32 width, height;
    u32 texWidth, texHeight;
} decoded_image;
//C2D_Image load_png(const char *path, bool *valid) {
bool decode_png(const char *path, decoded_image *decoded) {
    decoded->pixels = NULL;
    // stb_image.h currently has numerous issues regarding animated GIFs, we will skip embedding GIFs for now to keep ourselves from crashing.
    int format = whatformat(path);
    if (format == 0 || format == 2) {
        goto skip;
    }

    int width, height, channels;
    u32 *rgba_raw = (u32 *)stbi_load(path, &width, &height, &channels, 4);
    if (!rgba_raw) {
        // Image could not be loaded, typically due to the image itself being completely missing.
        goto skip;
    }

    int image_width = width;
    int image_height = height;

    float scale = 1.0f;

    if (image_width > 256)
        scale = 256.0f / image_width;

    if (image_height * scale > 512)
        scale = 512.0f / image_height;

    image_width = (int)(width * scale);
    image_height = (int)(height * scale);

    if (image_width < 1) image_width = 1;
    if (image_height < 1) image_height = 1;

    /*C3D_Tex *tex = (C3D_Tex *)malloc(sizeof(C3D_Tex));
    Tex3DS_SubTexture *subtex = (Tex3DS_SubTexture *)malloc(sizeof(Tex3DS_SubTexture));*/

    u32 tex_width = clamp(next_pow2(image_width), 64, 1024);
    u32 tex_height = clamp(next_pow2(image_height), 64, 1024);

    decoded->pixels = malloc(tex_width * tex_height * sizeof(u32));
    if (!decoded->pixels) {
        free(rgba_raw);
        goto skip;
    }
    decoded->width = image_width;
    decoded->height = image_height;
    decoded->texWidth = tex_width;
    decoded->texHeight = tex_height;
    memset(decoded->pixels, 0, tex_width * tex_height * sizeof(u32));

    /*C3D_TexInit(tex, tex_width, tex_height, GPU_RGBA8);
    C3D_TexSetFilter(tex, GPU_LINEAR, GPU_NEAREST);

    subtex->width = image_width;
    subtex->height = image_height;
    subtex->left = 0.0f;
    subtex->top = 1.0f;
    subtex->right = (float)image_width / (float)tex_width;
    subtex->bottom = 1.0f - ((float)image_height / (float)tex_height);

    memset(tex->data, 0, tex_width * tex_height * 4);
    */
    for (u32 i = 0; i < image_height; i++) {
        for (u32 j = 0; j < image_width; j++) {
            u32 src_x = j * width / image_width;
            u32 src_y = i * height / image_height;
            u32 src_idx = src_y * width + src_x;
            u32 abgr_px = rgba_to_abgr(rgba_raw[src_idx]);
            u32 dst_offset = ((((i >> 3) * (tex_width >> 3) + (j >> 3)) << 6) + ((j & 1) | ((i & 1) << 1) | ((j & 2) << 1) | ((i & 2) << 2) | ((j & 4) << 2) | ((i & 4) << 3)));
            //((u32 *)tex->data)[dst_offset] = abgr_px;
            decoded->pixels[dst_offset] = abgr_px;
        }
    }

    free(rgba_raw);
    return true;
    /*
    C2D_Image image;
    image.tex = tex;
    image.subtex = subtex;
    *valid = true;
    return image;
    */

    skip:
        return false;
}

/*

    Embed Handlers

*/


int cGET(const char *url, const char *filename) {
    const char *host = strstr(url, "://");
    if (host) {
        host += 3;
        if (!strncasecmp(host, "localhost", 9)) return -1;
    }
    CURL *curl = curl_easy_init();
    if (!curl) return -1;

    FILE *file = fopen(filename, "wb");
    if (!file) {
        curl_easy_cleanup(curl);
        return -1;
    }

    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:136.0) Gecko/20100101 Firefox/136.0");
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);

    CURLcode res = curl_easy_perform(curl);
    fclose(file);
    curl_easy_cleanup(curl);

    return (res == CURLE_OK) ? 0 : -1;
}

C2D_TextBuf sbuffer;
C2D_Text stext;

void DrawText(char *text, float x, float y, int z, float scaleX, float scaleY, u32 color, bool wordwrap) {
//    if (!sbuffer) {return;}
    C2D_TextBufClear(sbuffer);
    C2D_TextParse(&stext, sbuffer, text);
    C2D_TextOptimize(&stext);
    float wordwrapsize = 320.0f;

    if (!wordwrap) {
        C2D_DrawText(&stext, C2D_WithColor, x, y, z, scaleX, scaleY, color);
    }
    if (wordwrap) {
        C2D_DrawText(&stext, C2D_WithColor | C2D_WordWrap, x, y, z, scaleX, scaleY, color, wordwrapsize);
    }
}

typedef struct {
    char username[40];
    char message[366];
    char timestamp[6];
    char platform[10];
    C2D_Image image;
    bool hasImage;
    u32 id;
} MessageHistory;

MessageHistory history[800];
int msgCount = 0;

#define EMBED_QUEUE_MAX 8
typedef struct{
    char url[512];
    u32 messageID;
    int result;
    decoded_image decoded;
} embedJob;
static embedJob queue[EMBED_QUEUE_MAX];
static embedJob activeEmbed;

static int embedQueue = 0;
static int queueCount = 0;
static Thread embedT = NULL;
static u32 nMessageID = 1;

void remove_message(int index) {
    if (index < 0 || index >= msgCount) return;

    memmove(&history[index], &history[index + 1], (msgCount - index - 1) * sizeof(MessageHistory));

    msgCount--;
}

void append_message(char* username, char* message, C2D_Image *image) {
    if (msgCount > 798) {
        remove_message(0);
    }


    snprintf(history[msgCount].username, 40, "%s", username);
    snprintf(history[msgCount].message, 365, "%s", message);
    history[msgCount].timestamp[0] = '\0';
    history[msgCount].platform[0] = '\0';
    if (image != NULL) {
        history[msgCount].image = *image;
        history[msgCount].hasImage = true;
    } else {
        history[msgCount].hasImage = false;
    }

    history[msgCount].id = nMessageID++;
    msgCount += 1;
}

void queueEmbed(const char *url, u32 messageID) {
    if (queueCount >= EMBED_QUEUE_MAX)
        return;
    int slot = (embedQueue + queueCount) % EMBED_QUEUE_MAX;
    snprintf(queue[slot].url, sizeof(queue[slot].url), "%s", url);
    queue[slot].messageID = messageID;
    queueCount++;
}
void download(void *arg) {
    embedJob * job = (embedJob *)arg;
    job->decoded = (decoded_image){0};
    job->result = -5;
    int downloadResult = cGET(job->url, "sdmc:/3ds/aurorachat-v7/image.png");
    job->result = -6;

    if (downloadResult != 0) {
        job->result = -1;
        return;
    }
    if (!decode_png("sdmc:/3ds/aurorachat-v7/image.png", &job->decoded)) {
        job->result = -2;
        return;
    }
    if (!job->decoded.pixels) {
        job->result = -4;
        return;
    }
    if (!job->decoded.texWidth || !job->decoded.texHeight) {
        job->result = -3;
        return;
    }
    job->result = 0;
}

void update(void) {
    if (embedT) {
        if (threadJoin(embedT, 0) == 0) {
            threadFree(embedT);
            embedT = NULL;
            if (activeEmbed.result != 0) {
                char error[80];
                snprintf(error, sizeof(error), "embed worker result: %d",
                         activeEmbed.result);
                show_error(error);
            }
            if (activeEmbed.result == 0) {
                for (int i = 0; i < msgCount; i++) {
                    if (history[i].id == activeEmbed.messageID) {
                        u32 texWidth = activeEmbed.decoded.texWidth;
                        u32 texHeight = activeEmbed.decoded.texHeight;
                        if (!activeEmbed.decoded.pixels || !texWidth || !texHeight) {
                            char error[100];
                            snprintf(error, sizeof(error), "image: %p, %lu x %lu",
                                (void *)activeEmbed.decoded.pixels,
                                (unsigned long)texWidth,
                            (unsigned long)texHeight);
                            show_error(error);
                            break;
                        }
                        C3D_Tex *tex = malloc(sizeof(C3D_Tex));
                        Tex3DS_SubTexture *subtex = malloc(sizeof(Tex3DS_SubTexture));
                        if (!tex || !subtex) {
                            show_error("embed memory allocation failed");
                            free(tex);
                            free(subtex);
                            break;
                        }
                        if (!C3D_TexInit(tex, texWidth, texHeight, GPU_RGBA8)) {
                            char error[100];
                            snprintf(error, sizeof(error), "texture failed: %lu x %lu",
                                (unsigned long)activeEmbed.decoded.texWidth,
                                (unsigned long)activeEmbed.decoded.texHeight);
                            show_error(error);
                            free(tex);
                            free(subtex);
                            break;
                        }
                        C3D_TexSetFilter(tex, GPU_LINEAR, GPU_NEAREST);
                        memcpy(tex->data, activeEmbed.decoded.pixels, texWidth * texHeight * sizeof(u32));
                        C3D_TexFlush(tex);
                        subtex->width = activeEmbed.decoded.width;
                        subtex->height = activeEmbed.decoded.height;
                        subtex->left = 0.0f;
                        subtex->top = 1.0f;
                        subtex->right = (float)subtex->width / (float)activeEmbed.decoded.texWidth;
                        subtex->bottom = 1.0f - ((float)subtex->height / (float)activeEmbed.decoded.texHeight);
                        C2D_Image downloaded;
                        downloaded.tex = tex;
                        downloaded.subtex = subtex;
                        history[i].image = downloaded;
                        history[i].hasImage = true;
                        break;
                    }
                }
            }
            free(activeEmbed.decoded.pixels);
            activeEmbed.decoded.pixels = NULL;
        }
    }
    if (!embedT && queueCount > 0) {
        activeEmbed = queue[embedQueue];
        embedT = threadCreate(download, &activeEmbed, 0x100000, 0x32, -2, false);
        if (embedT) {
            embedQueue = (embedQueue + 1) % EMBED_QUEUE_MAX;
            queueCount--;
        }
    }
}

int scene = 2;
int selbtn = 1;

bool setupFromFailure = false;
int setupReturnScene = 2;

char username[21];
char password[21];

float chatscroll = 150.0;
int touch = 0;

int errcde = 0;
char errRes[30] = {0};

bool loggingIn = false;
bool registering = false;

bool die = false;

char servername[30] = {0};
char roomname[40] = {0};

char motd[1000] = {0};

char rules[4096] = {0};
bool rulesload = false;;
C2D_TextBuf rulesbuffer;
C2D_Text rulestext;

static char buffer[4096];
static size_t bufferlen = 0;

#define BROWSER_MAX 64
#define BROWSER_ROWS 8

typedef struct {
    char name[256];
    bool isDir;
} BrowserEntry;

static BrowserEntry browserEntries[BROWSER_MAX];
static int browserCount = 0;
static int browserSelected = 0;
static int browserOffset = 0;
static char browserPath[512] = "sdmc:/";

static char autoUploadPath[800] = {0};

static bool blue = false;

typedef struct {
    u16 x0, y0, x1, y1;
    bool blu;
} DrawLine;

static DrawLine drawLines[2048];
static int drawLineCount = 0;
static int drawLastX = -1;
static int drawLastY = -1;

bool isImageFile(const char *name);
int dcimimage(char *path, size_t pathSize, struct stat *latestStat) {
    DIR *dcim = opendir("sdmc:/DCIM");
    if (!dcim) return -1;
    path[0] = '\0';
    memset(latestStat, 0, sizeof(*latestStat));
    struct dirent *folder;
    while ((folder = readdir(dcim))) {
        if (folder->d_name[0] == '.')
            continue;
        char folderPath[800];
        snprintf(folderPath, sizeof(folderPath), "sdmc:/DCIM/%s", folder->d_name);
        struct stat folderStat;
        if (stat(folderPath, &folderStat) != 0 || !S_ISDIR(folderStat.st_mode))
            continue;
        DIR *dir = opendir(folderPath);
        if (!dir) continue;
        struct dirent *entry;
        while ((entry = readdir(dir))) {
            if (!isImageFile(entry->d_name))
                continue;
            char imagePath[800];
            snprintf(imagePath, sizeof(imagePath),
                     "%s/%s", folderPath, entry->d_name);
            struct stat imageStat;
            if (stat(imagePath, &imageStat) != 0 ||
                !S_ISREG(imageStat.st_mode))
                continue;
            if (path[0] && imageStat.st_mtime <= latestStat->st_mtime)
                continue;
            snprintf(path, pathSize, "%s", imagePath);
            *latestStat = imageStat;
        }
        closedir(dir);
    }

    closedir(dcim);
    return path[0] ? 0 : -1;
}

int saveDrawing(void) {
    static unsigned char pixels[320 * 240 * 3];
        memset(pixels, 255, sizeof(pixels));
        for (int i = 0; i < drawLineCount; i++) {
            int x0 = drawLines[i].x0;
            int y0 = drawLines[i].y0;
            int x1 = drawLines[i].x1;
            int y1 = drawLines[i].y1;
            int dx = abs(x1 - x0);
            int sx = x0 < x1 ? 1 : -1;
            int dy = -abs(y1 - y0);
            int sy = y0 < y1 ? 1 : -1;
            int err = dx + dy;

            while (1) {
                for (int py = y0 - 2; py <= y0 + 2; py++) {
                    for (int px = x0 - 2; px <= x0 + 2; px++) {
                        if (px >= 0 && px < 320 && py >= 0 && py < 240) {
                            int offset = (py * 320 + px) * 3;
                            pixels[offset] = 0;
                            pixels[offset + 1] = 0;
                            pixels[offset + 2] = drawLines[i].blu ? 255 : 0;
                        }
                    }
                }

                if (x0 == x1 && y0 == y1)
                    break;

                int e2 = 2 * err;

                if (e2 >= dy) {
                    err += dy;
                    x0 += sx;
                }

                if (e2 <= dx) {
                    err += dx;
                    y0 += sy;
                }
            }
        }

        return stbi_write_png(
            "sdmc:/3ds/aurorachat-v7/drawing.png",
            320, 240, 3, pixels, 320 * 3
        );
}

u32 themecolor;
u32 textcolor;
u32 textcolorinvert;

typedef struct {
    char name[50];
    u32 themecolor;
    u32 textcolor;
    u32 textcolorinvert;
    u32 btncolor;
    u32 selbtncolor;
} ThemeList;

ThemeList themes[50];
int themeCount = 0;
int currentTheme = 0;

typedef struct {
    char name[30];
} RoomList;

RoomList rooms[10];
int roomCount = 0;
int currentRoomID = 0;

void append_room(char* name) {
    sprintf(rooms[roomCount].name, name);
    roomCount++;
}

void append_theme(char* name, u32 themecolor, u32 textcolor, u32 textcolorinvert, u32 btncolor, u32 selbtncolor) {
    themes[themeCount].themecolor = themecolor;
    themes[themeCount].textcolor = textcolor;
    themes[themeCount].textcolorinvert = textcolorinvert;
    themes[themeCount].btncolor = btncolor;
    themes[themeCount].selbtncolor = selbtncolor;
    sprintf(themes[themeCount].name, name);
    themeCount++;
}

u32 btncolor(int btn) {
    if (selbtn == btn) {
        return themes[currentTheme].selbtncolor;
    } else {
        return themes[currentTheme].btncolor;
    }
}

int motdFrameCounter = 0;

char autologin_username[30];
char autologin_password[30];
bool autologin_ready = false;
int autologin_enabled = 1;

static CWAV bgm;
static CWAV veritypregnate;
static bool bgmload = false;
static bool pregnateload = false;
static bool verityknowing = false;
static int rtimer = 0;



int loadAudio(CWAV *audio, const char* filename) {
   cwavFileLoad(audio, filename, 1);
   if (audio->loadStatus != CWAV_SUCCESS) {
        cwavFileFree(audio);
        return 1;
   }
   return 0;
}

void audioLoopCheck() {
    if (bgmload && !verityknowing && !cwavIsPlaying(&bgm)) {
        cwavPlay(&bgm, 0, -1);
    }
}

void pregnate() {
    if (!pregnateload) return;
    if (verityknowing) {
        cwavStop(&veritypregnate, -1, -1);
        verityknowing = false;
        if (bgmload)
            cwavPlay(&bgm, 0, -1);
    } else {
        if (bgmload)
            cwavStop(&bgm, -1, -1);
        cwavPlayResult result = cwavPlay(&veritypregnate, 0, -1);
        if (result.playStatus == CWAV_SUCCESS) {
            verityknowing = true;
        } else if (bgmload) {
            cwavPlay(&bgm, 0, -1);
        }
    }
}

void markdown(char *text, float x, float y, float scale, u32 color) {
    char part[500];
    int j = 0;

    bool bold = false;
    bool italic = false;
    C3D_Mtx saved;
    float startX = x;
    float lineHeight = 30.0f * scale;

    for (int i = 0; ; i++) {
        int marker = 0;
        if (text[i] == '*') {
            while (text[i + marker] == '*' && marker < 3)
                marker++;
            bool matched = (marker == 1 && italic) || (marker == 2 && bold) || (marker ==3 && bold && italic);
            for (int k = i + marker; text[k]; ) {
                if (text[k] != '*') {
                    k++;
                    continue;
                }
                int closing = 0;
                while (text[k + closing] == '*' && closing < 3)
                    closing++;
                if (closing == marker) {
                    matched = true;
                    break;
                }
                k += closing;
            }
            if (!matched)
                marker = 0;
        }
        if (text[i] == '\0' || (text[i] == '*' && marker > 0)) {
            part[j] = '\0';
            int p = 0;
            while (part[p]) {
                if (part[p] == '\n') {
                    x = startX;
                    y += lineHeight;
                    p++;
                    continue;
                }
                int start = p;
                bool spaces = part[p] == ' ';
                if (spaces) {
                    while (part[p] == ' ')
                        p++;
                } else {
                    while (part[p] && part[p] != ' ' && part[p] != '\n')
                        p++;
                }
                int len = p - start;
                if (!len)
                    continue;
                char word[500];
                memcpy(word, part + start, len);
                word[len] = '\0';
                C2D_TextBufClear(sbuffer);
                C2D_TextParse(&stext, sbuffer, word);
                C2D_TextOptimize(&stext);
                float width;
                C2D_TextGetDimensions(&stext, scale, scale, &width, NULL);
                if (!spaces && x > startX && x + width > 395.0f) {
                    x = startX;
                    y += lineHeight;
                }
                if (!spaces) {
                    if (italic) {
                        C2D_ViewSave(&saved);
                        C2D_ViewTranslate(x, y);
                        C2D_ViewShear(-0.25f, 0.0f);
                        C2D_ViewTranslate(-x, -y);
                    }
                    C2D_DrawText(&stext, C2D_WithColor,
                                x, y, 0, scale, scale, color);
                    if (bold) {
                        C2D_DrawText(&stext, C2D_WithColor,
                                    x + 0.5f, y, 0, scale, scale, color);
                    }
                    if (italic) {
                        C2D_Flush();
                        C2D_ViewRestore(&saved);
                    }
                }
                x += width;
            }
            if (italic)
                x += 2.0f * scale;
            j = 0;
            if (text[i] == '\0') break;
            if (marker == 1)
                italic = !italic;
            else if (marker == 2)
                bold = !bold;
            else if (marker == 3) {
                bold = !bold;
                italic = !italic;
            }
            i += marker - 1;
        } else {
            part[j++] = text[i];
        }
    }
}

/*

    Config Handlers

*/

void readConfig() {
    FILE *f = fopen("sdmc:/3ds/aurorachat-v7/config.txt", "r");
    if (f == NULL) {
        return;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size < 0) {
        fclose(f); return;
    }
    fseek(f, 0, SEEK_SET);

    char *buf = malloc(size + 1);
    if (!buf) {
        fclose(f); return;
    }

    size_t n = fread(buf, 1, size, f);
    buf[n] = '\0';
    fclose(f);

    char *param1 = strtok(buf, "|\r\n");
    char *param2 = strtok(NULL, "|\r\n");
    char *param3 = strtok(NULL, "|\r\n");
    char *param4 = strtok(NULL, "|\r\n");
    char *param5 = strtok(NULL, "|\r\n");
    char *param6 = strtok(NULL, "|\r\n");

    if (!param1 && !param2 && !param3 && !param4) {
        show_error("There was an error trying to read your saved data.\nPlease log in, change your theme, or toggle autologin to update your settings file.");
        return;
    }

    currentTheme = atoi(param1);
    if (param4 != NULL)
        autologin_enabled = atoi(param4);

    if (param2 != NULL && (param3 != NULL)) {
        if (autologin_enabled == 1) {
            sprintf(autologin_username, "%s", param2);
            sprintf(autologin_password, "%s", param3);
            autologin_ready = true;
        }
    }

    if (param5 != NULL && param5[0] != '\0')
        snprintf(serverIP, sizeof(serverIP), "%s", param5);

    if (param6 != NULL && param6[0] != '\0')
        snprintf(serverPort, sizeof(serverPort), "%s", param6);
    if (!serverIP[0])
        snprintf(serverIP, sizeof(serverIP), "%s", DEFAULT_IP);
    if (!serverPort[0])
        snprintf(serverPort, sizeof(serverPort), "%s", DEFAULT_PORT);

    fclose(f);

}

void writeConfig() {
    mkdir("sdmc:/3ds/", 777);
    mkdir("sdmc:/3ds/aurorachat-v7", 777);
    FILE *f = fopen("sdmc:/3ds/aurorachat-v7/config.txt", "w");
    if (f == NULL) {
        return;
    }

    const char *savedUsername = username[0] ? username : autologin_username;
    const char *savedPassword = password[0] ? password : autologin_password;

    fprintf(f, "%d|%s|%s|%d|%s|%s|\n",
            currentTheme, savedUsername, savedPassword, autologin_enabled, serverIP, serverPort);
    fclose(f);
}

void encode(char *dst, const char *src, size_t size) {
    int j = 0;
    for (int i = 0; src[i] != '\0' && j < size - 1; i++) {
        if (src[i] == '%' || src[i] == '|' || src[i] == '\n') {
            if (j + 3 >= size) break;
            dst[j++] = '%';
            if (src[i] == '%') {
                dst[j++] = '2';
                dst[j++] = '5';
            } else if (src[i] == '|') {
                dst[j++] = '7';
                dst[j++] = 'C';
            } else {
                dst[j++] = '0';
                dst[j++] = 'A';
            }
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

void decode(char *dst, const char *src, size_t size) {
    int j = 0;
    for (int i = 0; src[i] != '\0' && j < size - 1; i++) {
        if (src[i] == '%' && src[i + 1] && src[i + 2]) {
            char hex[3] = {src[i + 1], src[i + 2], '\0'};
            dst[j++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

bool isImageFile(const char *name) {
    const char *ext = strrchr(name, '.');
    return ext && (
        !strcasecmp(ext, ".png") ||
        !strcasecmp(ext, ".jpg") ||
        !strcasecmp(ext, ".jpeg")
    );
}

int loadBrowserDirectory(void) {
    DIR *dir = opendir(browserPath);
    if (!dir) return -1;

    browserCount = 0;
    browserSelected = 0;
    browserOffset = 0;

    struct dirent *entry;

    while ((entry = readdir(dir)) && browserCount < BROWSER_MAX) {
        if (entry->d_name[0] == '.')
            continue;
        char fullPath[800];
        snprintf(fullPath, sizeof(fullPath), "%s%s%s",
                 browserPath,
                 strcmp(browserPath, "sdmc:/") ? "/" : "",
                 entry->d_name);
        struct stat st;
        if (entry->d_type != DT_DIR && entry->d_type != DT_REG &&
            stat(fullPath, &st) != 0)
            continue;
        bool isDir = entry->d_type == DT_DIR || (entry->d_type != DT_REG && S_ISDIR(st.st_mode));
        if (!isDir && !isImageFile(entry->d_name))
            continue;
        snprintf(browserEntries[browserCount].name,
                 sizeof(browserEntries[browserCount].name),
                 "%s", entry->d_name);
        browserEntries[browserCount].isDir = isDir;
        browserCount++;
    }
    closedir(dir);
    return 0;
}

void browserParent(void) {
    if (!strcmp(browserPath, "sdmc:/"))
        return;

    char *slash = strrchr(browserPath, '/');

    if (!slash || slash <= browserPath + 5)
        strcpy(browserPath, "sdmc:/");
    else
        *slash = '\0';
}

bool frdReady = false;
bool frdLoggedIn = false;

void friendstatus(const char *room) {
    if (!frdLoggedIn) return;
    char status[FRIEND_GAME_MODE_DESCRIPTION_LEN] = {0};
    if (room && room[0]) {
        snprintf(status, sizeof(status), "in #%s", room);
    } else {
        strcpy(status, "in menus");
    }
    FriendGameModeDescription desc = {0};
    for (int i = 0; status[i] && i < FRIEND_GAME_MODE_DESCRIPTION_LEN - 1; i++)
        desc[i] = (u16)(unsigned char)status[i];
    FRD_UpdateGameModeDescription(&desc);
}

const char *getSystemModel(u8 model) {
    switch (model) {
        case CFG_MODEL_3DS:
            return "3DS";
        case CFG_MODEL_3DSXL:
            return "3DSXL";
        case CFG_MODEL_N3DS:
            return "N3DS";
        case CFG_MODEL_2DS:
            return "2DS";
        case CFG_MODEL_N3DSXL:
            return "N3DSXL";
        case CFG_MODEL_N2DSXL:
            return "N2DSXL";
        default:
            return "evilmode";
    }
}

int main(int argc, char* argv[])
{
    int sock = -1;
    int flags = 0;
    fsInit();
    romfsInit();
	gfxInitDefault();
	C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    ndspInit();
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    cwavUseEnvironment(CWAV_ENV_DSP);
    if (loadAudio(&bgm, "romfs:/bgm.cwav") == 0) {
        cwavPlayResult result = cwavPlay(&bgm, 0, -1);
        if (result.playStatus == CWAV_SUCCESS) {
            bgmload = true;
        } else {
            cwavFileFree(&bgm);
        }
    }
    if (loadAudio(&veritypregnate, "romfs:/pregnate.cwav") == 0) {
            pregnateload = true;
        }
    C2D_Prepare();
    C3D_RenderTarget* top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
	C3D_RenderTarget* bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    httpcInit(0x100000);
    frdReady = R_SUCCEEDED(frdInit(true));

    if (frdReady) {
        bool loggedIn = false;

        if (R_SUCCEEDED(FRD_HasLoggedIn(&loggedIn)) && loggedIn) {
            frdLoggedIn = true;
        } else {
            Handle frdEvent;

            if (R_SUCCEEDED(svcCreateEvent(&frdEvent, RESET_ONESHOT))) {
                if (R_SUCCEEDED(FRD_Login(frdEvent)) &&
                    R_SUCCEEDED(svcWaitSynchronization(frdEvent, 10000000000ULL))) {
                    loggedIn = false;
                frdLoggedIn = R_SUCCEEDED(FRD_HasLoggedIn(&loggedIn)) && loggedIn;
                    }
                    svcCloseHandle(frdEvent);
            }
        }
    }

    sbuffer = C2D_TextBufNew(300000);
    rulesbuffer = C2D_TextBufNew(10000);

	u32 *soc_buffer = memalign(0x1000, 0x100000);
    if (!soc_buffer) {
        show_error("The soc_buffer could not be allocated.");
    }
    if (socInit(soc_buffer, 0x100000) != 0) {
        show_error("socInit failed.");
    }
    readConfig();

    sock = socket(AF_INET, SOCK_STREAM, 0);

    if (sock < 0) {
        show_error("Could not create socket.");
    } else {
        struct sockaddr_in server;
        memset(&server, 0, sizeof(server));
        server.sin_family = AF_INET;
        server.sin_port = htons(atoi(serverPort));
        server.sin_addr.s_addr = inet_addr(serverIP);

        if (connect(sock, (struct sockaddr*)&server, sizeof(server)) != 0) {
            show_error("Aurorachat failed to connect to the server.\nPlease close the app and try again, if the issue persists, the servers may be down.");

            closesocket(sock);
            sock = -1;

            scene = 11;
            setupFromFailure = true;
            setupReturnScene = 2;
        }
    }

    u8 model = 0xFF;

    if (R_SUCCEEDED(cfguInit())) {
        CFGU_GetSystemModel(&model);
        cfguExit();
    }

    const char *detectsystem = getSystemModel(model);

    char platformmsg[32];
    sprintf(platformmsg, "platform|%s|\n", detectsystem);
    send(sock, platformmsg, strlen(platformmsg), 0);

    setupFromFailure = false;
    scene = 2;
    selbtn = 1;

    curl_global_init(CURL_GLOBAL_DEFAULT);

    flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);


    append_theme("Light", C2D_Color32(255, 255, 255, 255), C2D_Color32(0, 0, 0, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(0, 0, 170, 255), C2D_Color32(0, 0, 255, 255));
    append_theme("Dark", C2D_Color32(0, 0, 0, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(0, 0, 170, 255), C2D_Color32(0, 0, 255, 255));
    append_theme("Blue + Green", C2D_Color32(19, 22, 137, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(0, 63, 53, 255), C2D_Color32(0, 138, 116, 255));
    append_theme("Green + Blue", C2D_Color32(0, 63, 53, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(19, 22, 137, 255), C2D_Color32(19, 22, 180, 255));
    append_theme("Aurora Purple", C2D_Color32(108, 0, 152, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(255, 255, 255, 255), C2D_Color32(83, 0, 116, 255), C2D_Color32(0, 0, 0, 255));
    append_theme("Uzi's evil purple of doom and despair", C2D_Color32(145, 0, 118, 232), C2D_Color32(0, 0, 0, 255), C2D_Color32(131, 40, 145, 107), C2D_Color32(0, 0, 170, 255), C2D_Color32(0, 0, 255, 255));


    append_room("general");
    append_room("bots");

	// Main loop
	while (aptMainLoop())
	{

		hidScanInput();
        audioLoopCheck();

        if (scene == 5) {
            if (rtimer > 0)
            rtimer--;
        if (hidKeysDown() & KEY_R) {
            if (rtimer > 0) {
                pregnate();
                rtimer = 0;
            } else {
                rtimer = 30;
            }
        }
    } else {
        rtimer = 0;
    }


        if ((scene == 1 || scene == 12) && (hidKeysHeld() & KEY_TOUCH)) {
            touchPosition touchPos;
            hidTouchRead(&touchPos);
            if (hidKeysDown() & KEY_TOUCH)
                touch = touchPos.py;
            if (scene == 1)
                chatscroll += touchPos.py - touch;
            else
                chatscroll -= touchPos.py - touch;

            touch = touchPos.py;
        }

		fd_set readfds;

        FD_ZERO(&readfds);
        FD_SET(sock, &readfds);

        char tempbuffer[1024];
        ssize_t len = recv(sock, tempbuffer, sizeof(tempbuffer) - 1, 0);

        if (len == 0) {
            show_error("Connection interrupted.\nThe app will now close.");
            die = true;
        }

        if (len < 0) {
            goto skip_recv;
        }

        tempbuffer[len] = '\0';

        if (bufferlen + len >= 4096) {
            bufferlen = 0;
        }

        memcpy(buffer + bufferlen, tempbuffer, len);
        bufferlen += len;
        buffer[bufferlen] = '\0';

        char *line_start = buffer;
        char *newline_pos;

        while ((newline_pos = strchr(line_start, '\n')) != NULL) {
            *newline_pos = '\0';

            if (newline_pos > line_start) {

                char* line = line_start;

    char *cmd = strtok(line, "|");
    char *param1 = strtok(NULL, "|");
    char *param2 = strtok(NULL, "|");
    char *param3 = strtok(NULL, "|");
    char *param4 = strtok(NULL, "|");

    if (cmd && (!strcmp(cmd, "ok") || param1 || !strcmp(cmd, "rules"))) {

        if (!strcmp(cmd, "msg")) {
            decode(param1, param1, strlen(param1) + 1);
            decode(param2, param2, strlen(param2) + 1);
            if (strstr(param2, "/embeds/") != NULL) {
                append_message(param1, param2, NULL);
                queueEmbed(param2, history[msgCount - 1].id);
            } else {
                append_message(param1, param2, NULL);
            }
            if (param3 != NULL) {
                time_t timestamp = atoll(param3);
                struct tm *timeinfo = localtime(&timestamp);

                if (timeinfo != NULL) {
                    strftime(history[msgCount - 1].timestamp,
                             sizeof(history[msgCount - 1].timestamp),
                             "%H:%M", timeinfo);
                }
            }
            if (param4 != NULL) {
                snprintf(history[msgCount - 1].platform,
                         sizeof(history[msgCount -1].platform), "%s", param4);

            }
            char totalmessage[500];
            if (param3 != NULL) {
                time_t timestamp = atoll(param3);
                struct tm *timeinfo = localtime(&timestamp);

                if (timeinfo != NULL) {
                    sprintf(history[msgCount - 1].timestamp, "%02d:%02d",
                            timeinfo->tm_hour, timeinfo->tm_min);
                }
            }

            chatscroll -= 15;
            int timesToExt = 0;
            timesToExt = strlen(totalmessage) / 39;
            for (int i = 0; i < timesToExt; i++) {
                chatscroll -= 14;
            }
        }

        if (!strcmp(cmd, "hello")) {
            sprintf(servername, "%s", param2);
		}

        if (!strcmp(cmd, "motd")) {
            decode(motd, param1, sizeof(motd));
		}

		if (!strcmp(cmd, "rules")) {
            if (param1)
                decode(rules, param1, sizeof(rules));
            else
                rules[0] = '\0';

            C2D_TextBufClear(rulesbuffer);
            if (rules[0]) {
                C2D_TextParse(&rulestext, rulesbuffer, rules);
                C2D_TextOptimize(&rulestext);
            }
            rulesload = true;
        }

        if (!strcmp(cmd, "ipbanned")) {
            show_error("Your IP address is banned.\nThe app will now close.");
            die = true;
            goto freedom;
		}

        if (!strcmp(cmd, "ok")) {
            errcde = 1;
            if (registering) {
                char sender[200];
                registering = false;
                loggingIn = true;
                sprintf(sender, "login|%s|%s|\njoin|general|\nhistory|1000|\nmotd|\n", username, password);
                send(sock, sender, strlen(sender), flags);
            }
            else if (loggingIn) {
                loggingIn = false;
                exclusiveModeEnter();
                scene = 5;
                selbtn = 1;
                friendstatus(roomname);
                }
            }

        if (!strcmp(cmd, "err")) {
            errcde = 2;
            sprintf(errRes, "%s", param1);
		}

        if (param1 != NULL && !strcmp(param1, "banned") && (errcde = 2)) {
            char bnerror[150];
            sprintf(bnerror, "You are banned, reason:\n\n%s", param2);
            show_error(bnerror);
            die = true;
        }

                if (registering && (errcde == 2)) {
                    if (!strcmp(errRes, "user_exists")) {
                        show_error("Username is already taken.");
                        scene = 2;
                        registering = false;
                        goto freedom;
                        selbtn = 1;
                    }
                    if (!strcmp(errRes, "register_failure")) {
                        show_error("Registration failed.\nTry a different username perhaps?");
                        scene = 2;
                        registering = false;
                        goto freedom;
                        selbtn = 1;
                    }
                    if (!strcmp(errRes, "args_bad")) {
                        show_error("The username or password you specified are invalid.\nPlease try again with new credentials.");
                        scene = 2;
                        registering = false;
                        goto freedom;
                        selbtn = 1;
                    }
                    if (!strcmp(errRes, "register_disabled")) {
                        show_error("registration is currently disabled.\nplease try again later.\nthe app will now close.");
                        die = true;
                        goto freedom;
                    }
                }

                if (loggingIn && (errcde == 2)) {
                    if (!strcmp(errRes, "bad_login")) {
                        show_error("The credentials you provided are invalid.\nPlease try again.");
                        scene = 2;
                        loggingIn = false;
                        goto freedom;
                        selbtn = 1;
                    }
                    if (!strcmp(errRes, "args_bad")) {
                        show_error("The username or password you specified are invalid.\nPlease try again with new credentials.");
                        scene = 2;
                        loggingIn = false;
                        goto freedom;
                        selbtn = 1;
                    }
                }

                freedom:
                    errcde = 0;
                    if (die) break;
            }
            }

            line_start = newline_pos + 1;
        }

        size_t remaining = bufferlen - (line_start - buffer);
        if (remaining > 0 && line_start != buffer) {
            memmove(buffer, line_start, remaining);
        }
        bufferlen = remaining;

        skip_recv:
        update();

        if (die == true) {
            break;
        }

        if (scene == 1) {
		    if (hidKeysDown() & KEY_A) {
			    char message[365];
			    SwkbdState swkbd;
                swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, 365);
                swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT);
                swkbdSetHintText(&swkbd, "Enter a message...");

			    swkbdInputText(&swkbd, message, sizeof(message));

			    char encoded[1100];
                char toSend[1200];
                encode(encoded, message, sizeof(encoded));

			    sprintf(toSend, "msg|%s|\n", encoded);
			    send(sock, toSend, strlen(toSend), flags);
		    }
		    if (hidKeysDown() & KEY_SELECT) {
                strcpy(browserPath, "sdmc:/");
                if (loadBrowserDirectory() == 0)
                    scene = 10;
                else
                    show_error("couldn't open sd card");
            }

            if (hidKeysDown() & KEY_Y) {
                drawLineCount = 0;
                drawLastX = -1;
                drawLastY = -1;
                scene = 13;
            }
        }

        if (scene == 7) {
		    if (hidKeysDown() & KEY_Y) {
			    char croomname[30];
			    SwkbdState swkbd;
                swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, 30);
                swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT);
                swkbdSetHintText(&swkbd, "Enter a room name\n@[username] to DM. Both users need to do this.");
			    swkbdInputText(&swkbd, croomname, sizeof(croomname));

                if (croomname[0]) {
                    char sender[150];
                    memset(history, 0, sizeof(history));
                    msgCount = 0;
                    chatscroll = 150;
                    if (croomname[0] == '@') {
                        append_message("Local", "Welcome to DMs! Please note that both users must be actively DMing each other at the same time for it to work.", NULL);
                    } else {
                        append_message("Local", "Welcome to aurorachat!", NULL);
                    }
                    sprintf(sender, "join|%s|\nhistory|1000|\n", croomname);
                    send(sock, sender, strlen(sender), flags);
                    sprintf(roomname, "%s", croomname);
                    friendstatus(roomname);
                    scene = 1;
                }
            }
        }
			    /*char sender[150];

			    memset(history, 0, sizeof(history));
                msgCount = 0;
                chatscroll = 150;
                append_message("Local", "Welcome to aurorachat!", NULL);
                sprintf(sender, "join|%s|\nhistory|1000|\n", croomname);
                send(sock, sender, strlen(sender), flags);
                sprintf(roomname, "%s", croomname);
                scene = 1;
		    }*/
            /*if (hidKeysDown() & KEY_A && (selbtn == 1)) {
			    char croomname[30];
			    SwkbdState swkbd;
                swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, 30);
                swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT);
                swkbdSetHintText(&swkbd, "Type someone's username...");

			    swkbdInputText(&swkbd, croomname, sizeof(croomname));

			    char sender[150];

			    memset(history, 0, sizeof(history));
                msgCount = 0;
                chatscroll = 150;
                append_message("Local", "Welcome to DMs! Please note that both users must be actively DMing each other at the same time for it to work.", NULL);
                sprintf(sender, "join|@%s|\nhistory|1000|\n", croomname);
                send(sock, sender, strlen(sender), flags);
                sprintf(roomname, "@%s", croomname);
                scene = 1;
		    }
        }*/


        if (scene == 3) {
            if (hidKeysDown() & KEY_A) {
                if (selbtn == 1) {
			        SwkbdState swkbd;
                    swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 1, 20);
                    swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT);
                    swkbdSetHintText(&swkbd, "Enter a username...");
                    if (username != NULL)
                        swkbdSetInitialText(&swkbd, username);

			        swkbdInputText(&swkbd, username, sizeof(username));
                }
            }
            if (hidKeysDown() & KEY_A) {
                if (selbtn == 2) {
			        SwkbdState swkbd;
                    swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 1, 20);
                    swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT);
                    swkbdSetHintText(&swkbd, "Enter a password...");
                    if (password != NULL)
                        swkbdSetInitialText(&swkbd, password);

			        swkbdInputText(&swkbd, password, sizeof(password));
                }
            }
            if (hidKeysUp() & KEY_A) {
                if (selbtn == 3) {
                    char sender[200];
                    strcpy(roomname, "general");
                    sprintf(sender, "login|%s|%s|\njoin|general|\nhistory|1000\nmotd|\n", username, password);
			        send(sock, sender, strlen(sender), flags);
                    loggingIn = true;
                    writeConfig();
                }
            }
        }

        if (scene == 4) {
            if (hidKeysDown() & KEY_A) {
                if (selbtn == 1) {
			        SwkbdState swkbd;
                    swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 1, 20);
                    swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT);
                    swkbdSetHintText(&swkbd, "Enter a username...");
                    if (username != NULL)
                        swkbdSetInitialText(&swkbd, username);

			        swkbdInputText(&swkbd, username, sizeof(username));
                }
            }
            if (hidKeysDown() & KEY_A) {
                if (selbtn == 2) {
			        SwkbdState swkbd;
                    swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 1, 20);
                    swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT);
                    swkbdSetHintText(&swkbd, "Enter a password...");
                    if (password != NULL)
                        swkbdSetInitialText(&swkbd, password);

			        swkbdInputText(&swkbd, password, sizeof(password));
                }
            }
            if (hidKeysUp() & KEY_A) {
                if (selbtn == 3) {
                    char sender[200];
                    strcpy(roomname, "general");
                    sprintf(sender, "register|%s|%s|\n", username, password);
                    //\nlogin|%s|%s|\njoin|general|\nhistory|1000|\nmotd\n
			        send(sock, sender, strlen(sender), flags);
                    registering = true;
                    writeConfig();
                }
            }
        }

        if (scene == 13) {
            if (hidKeysUp() & KEY_B) {
                scene = 1;
                drawLastX = -1;
                hidScanInput();
            }
            if (hidKeysDown() & KEY_X) {
                blue = !blue;
            }
            if (hidKeysHeld() & KEY_TOUCH) {
                touchPosition pos;
                hidTouchRead(&pos);
                if (drawLastX < 0) {
                    if (drawLineCount < 2048) {
                        drawLines[drawLineCount] = (DrawLine) {
                            pos.px, pos.py, pos.px, pos.py, blue
                        };
                        drawLineCount++;
                    }
                } else if ((drawLastX != pos.px || drawLastY != pos.py) && drawLineCount < 2048) {
                    drawLines[drawLineCount] = (DrawLine) {
                        drawLastX, drawLastY, pos.px, pos.py, blue
                    };
                    drawLineCount++;
                }
                drawLastX = pos.px;
                drawLastY = pos.py;
            } else {
                drawLastX = -1;
                drawLastY = -1;
            }
            if (hidKeysDown() & KEY_A) {
                if (saveDrawing()) {
                    snprintf(autoUploadPath, sizeof(autoUploadPath), "%s", "sdmc:/3ds/aurorachat-v7/drawing.png");
                    scene = 10;
                } else {
                    show_error("couldn't save drawing");
                }
            }
        }


        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);

        C2D_TargetClear(top, themes[currentTheme].themecolor);
        C2D_TargetClear(bottom, themes[currentTheme].themecolor);

		C2D_SceneBegin(top);

        if (scene == 11) {
            C2D_SceneBegin(top);

            C2D_DrawRectSolid(0, 0, 0, 500, 50, C2D_Color32(0, 0, 20, 255));
            C2D_DrawRectSolid(0, 50, 0, 500, 50, btncolor(1));
            C2D_DrawRectSolid(0, 100, 0, 500, 50, btncolor(2));
            C2D_DrawRectSolid(0, 150, 0, 500, 50, btncolor(3));

            DrawText("Server Setup", 145, 15, 0, 0.6, 0.6,
                     themes[currentTheme].textcolorinvert, true);

            char iptext[50];
            char porttext[50];

            sprintf(iptext, "Server IP: %s", serverIP);
            sprintf(porttext, "Port: %s", serverPort);

            DrawText(iptext, 5, 65, 0, 0.6, 0.6,
                     themes[currentTheme].textcolorinvert, true);

            DrawText(porttext, 5, 115, 0, 0.6, 0.6,
                     themes[currentTheme].textcolorinvert, true);

            DrawText("Save and Connect", 5, 165, 0, 0.6, 0.6,
                     themes[currentTheme].textcolorinvert, true);

            C2D_SceneBegin(bottom);

            DrawText(": Select\n: Navigate\n: Back",
                     5, 5, 0, 0.5, 0.5,
                     themes[currentTheme].textcolor, true);

            if (hidKeysDown() & KEY_DOWN)
                selbtn++;

            if (hidKeysDown() & KEY_UP)
                selbtn--;

            if (selbtn < 1)
                selbtn = 3;

            if (selbtn > 3)
                selbtn = 1;

            if (hidKeysDown() & KEY_B) {
                if (setupFromFailure) {
                    die = true;
                } else {
                    scene = setupReturnScene;
                    selbtn = 1;
                }
            }

            if (hidKeysDown() & KEY_A) {
                if (selbtn == 1) {
                    SwkbdState swkbd;
                    swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 1, 15);
                    swkbdSetFeatures(&swkbd, SWKBD_PREDICTIVE_INPUT);
                    swkbdSetHintText(&swkbd, "enter server ip");
                    swkbdSetInitialText(&swkbd, serverIP);
                    swkbdInputText(&swkbd, serverIP, sizeof(serverIP));
                }

                if (selbtn == 2) {
                    SwkbdState swkbd;
                    swkbdInit(&swkbd, SWKBD_TYPE_NUMPAD, 1, 5);
                    swkbdSetHintText(&swkbd, "default is 7070");
                    swkbdSetInitialText(&swkbd, serverPort);
                    swkbdInputText(&swkbd, serverPort, sizeof(serverPort));
                }

                if (selbtn == 3) {
                    int port = atoi(serverPort);
                    u32 ip = inet_addr(serverIP);

                    if (!serverIP[0] || ip == INADDR_NONE || port < 1 || port > 65535) {
                        show_error("enter a valid address and port");
                    } else {
                        writeConfig();

                        if (sock >= 0) {
                            closesocket(sock);
                            sock = -1;
                        }

                        sock = socket(AF_INET, SOCK_STREAM, 0);

                        if (sock >= 0) {
                            struct sockaddr_in server;
                            memset(&server, 0, sizeof(server));
                            server.sin_family = AF_INET;
                            server.sin_port = htons(port);
                            server.sin_addr.s_addr = ip;

                            if (connect(sock, (struct sockaddr*)&server, sizeof(server)) != 0) {
                                closesocket(sock);
                                sock = -1;
                            }
                        }

                        if (sock < 0) {
                            show_error("couldn't connect\ncheck the address and port");
                        } else {
                            int socketFlags = fcntl(sock, F_GETFL, 0);
                            if (socketFlags >= 0)
                                fcntl(sock, F_SETFL, socketFlags | O_NONBLOCK);

                            char platformmsg[32];
                            sprintf(platformmsg, "platform|%s|\n", detectsystem);
                            send(sock, platformmsg, strlen(platformmsg), 0);

                            setupFromFailure = false;
                            scene = setupReturnScene;
                            selbtn = (setupReturnScene == 8) ? -1 : 1;
                            hidScanInput();
                        }
                    }
                }
            }
        }

        if (scene == 12) {
            /*
            C2D_SceneBegin(top);

            C2D_DrawRectSolid(0, 0, 0, 500, 29, themes[currentTheme].themecolor);
            DrawText("rules", 5, 2, 0, 0.7, 0.7, themes[currentTheme].textcolor, true);


            if (!rulesload) {
            } else if (!rules[0]) {
                DrawText("server has no rules", 5, 40, 0, 0.5, 0.5, themes[currentTheme].textcolor, true);
            } else {
                C2D_DrawText(&rulestext, C2D_WithColor | C2D_WordWrap, 5, 35 - chatscroll, 0, 0.5, 0.5, themes[currentTheme].textcolor, 320.0f);
            }
            */

            C2D_SceneBegin(bottom);

            if (!rulesload) {
                DrawText("loading", 5, 40, 0, 0.5, 0.5, themes[currentTheme].textcolor, true);
            } else if (!rules[0]) {
                DrawText("server has no rules", 5, 40, 0, 0.5, 0.5, themes[currentTheme].textcolor, true);
            } else {
                C2D_DrawText(&rulestext, C2D_WithColor | C2D_WordWrap, 5, 35 - chatscroll, 0, 0.5, 0.5, themes[currentTheme].textcolor, 310.0f);
            }
            C2D_DrawRectSolid(0, 190, 0, 320, 50, themes[currentTheme].themecolor);
            DrawText(": Scroll rules\n: Return to menu", 5, 200, 0, 0.5, 0.5, themes[currentTheme].textcolor, true);

            C2D_SceneBegin(top);

            if (rulesload && rules[0]) {
                C2D_DrawText(&rulestext, C2D_WithColor | C2D_WordWrap, 5, 245 - chatscroll, 0, 0.5, 0.5, themes[currentTheme].textcolor, 310.0f);
            }


            if (hidKeysHeld() & KEY_UP)
                chatscroll -= 3;

            if (hidKeysHeld() & KEY_DOWN)
                chatscroll += 3;

            if (hidKeysDown() & KEY_B) {
                scene = 5;
                selbtn = 4;
            }
        }

        if (scene == 1 || scene == 13) {
            C2D_SceneBegin(top);
            float y = chatscroll;
            char totalmessage[500];

            for (int i = 0; i < msgCount; i++) {
                if (history[i].timestamp[0] != '\0') {
                    if (history[i].platform[0] != '\0') {
                        sprintf(totalmessage, "[%s] (%s) <%s>: %s",
                            history[i].timestamp, history[i].platform, history[i].username, history[i].message);
                    } else {
                        sprintf(totalmessage, "[%s] <%s>: %s",
                            history[i].timestamp, history[i].username, history[i].message);
                    }
                } else {
                    sprintf(totalmessage, "<%s>: %s",
                        history[i].username, history[i].message);
                }

                int timesToExt = strlen(totalmessage) / 39;
                int lineH = 15 + timesToExt * 14;

                if (history[i].hasImage == true) {
                    lineH += (int)(history[i].image.subtex->height * 0.4f);
                }

                if (y + lineH >= 0 && y <= 240) {
                    markdown(totalmessage, 5, y, 0.5, themes[currentTheme].textcolor);
                    if (history[i].hasImage == true)
                        C2D_DrawImageAt(history[i].image, 50, y + lineH - history[i].image.subtex->height * 0.4f, 0, NULL, 0.4f, 0.4f);
                }

                y += lineH;

                if (y > 240)
                    break;
            }

            C2D_DrawRectSolid(0, 0, 0, 600, 29, themes[currentTheme].themecolor);
            char serverinfo[100] = {0};
            if (servername != NULL)
                sprintf(serverinfo, "#%s [%s]", roomname, servername);
            if (serverinfo != NULL)
                DrawText(serverinfo, 5, 0, 0, 0.7, 0.7, themes[currentTheme].textcolor, true);

            C2D_SceneBegin(bottom);
            if (scene == 1) {
                DrawText(": Send message\n: Scroll chat\n: Return to room selection",
                    5, 5, 0, 0.5, 0.5,
                    themes[currentTheme].textcolor, true);

                if (hidKeysUp() & KEY_B) {
                scene = 7;
                selbtn = 1;
                friendstatus(NULL);
                }

                if (hidKeysHeld() & KEY_UP) {
                    chatscroll += 3;
                }
                if (hidKeysHeld() & KEY_DOWN) {
                    chatscroll -= 3;
                }
            }
        }

        if (scene == 7) {
            C2D_SceneBegin(top);

            int menuscroll = 0;
            menuscroll = 50 * selbtn;

            for (int i = 0; i < roomCount; i++) {
                C2D_DrawRectSolid(0, 50 * i - menuscroll, 0, 500, 50, btncolor(i));

                if (i != 0) {
                    DrawText(rooms[i].name, 5, 50 * i + 15 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
                } else {
                    DrawText(rooms[i].name, 5, 15 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
                }
            }

            if (hidKeysDown() & KEY_DOWN) {
                selbtn++;
            }
            if (hidKeysDown() & KEY_UP) {
                selbtn--;
            }

            if (selbtn < 0) {
                selbtn = roomCount - 1;
            }
            if (selbtn > roomCount - 1) {
                selbtn = 0;
            }

            C2D_SceneBegin(bottom);
            DrawText(": Select\n: Change room\n: Navigate\n: Return to menu", 5, 5, 0, 0.5, 0.5, themes[currentTheme].textcolor, true);

            if (hidKeysDown() & KEY_A) {
                if (selbtn >= 0 && selbtn < roomCount) {
                    char sender[150];
                    memset(history, 0, sizeof(history));
                    msgCount = 0;
                    chatscroll = 150;
                    append_message("Local", "Welcome to aurorachat!", NULL);
                    sprintf(sender, "join|%s|\nhistory|1000|\n", rooms[selbtn].name);
                    send(sock, sender, strlen(sender), flags);
                    sprintf(roomname, "%s", rooms[selbtn].name);
                    friendstatus(roomname);
                    scene = 1;
                }
            }
            if (hidKeysDown() & KEY_B) {
                scene = 5;
                selbtn = 1;
            }
        }

        if (scene == 2) {
            C2D_SceneBegin(top);
            C2D_DrawRectSolid(0, 0, 0, 500, 50, C2D_Color32(0, 0, 20, 255));
            C2D_DrawRectSolid(0, 50, 0, 500, 50, btncolor(1));
            C2D_DrawRectSolid(0, 100, 0, 500, 50, btncolor(2));
            C2D_DrawRectSolid(0, 150, 0, 500, 50, btncolor(3));

            DrawText("Account", 167, 15, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Sign In", 170, 65, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Register", 165, 115, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Server IP", 165, 165, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);

            if (hidKeysDown() & KEY_DOWN) {
                selbtn++;
            }
            if (hidKeysDown() & KEY_UP) {
                selbtn--;
            }

            if (selbtn < 1) {
                selbtn = 3;
            }
            if (selbtn > 3) {
                selbtn = 1;
            }

            if (hidKeysDown() & KEY_A) {
                if (selbtn == 1) {
                    scene = 3;
                }
                if (selbtn == 2) {
                    scene = 4;
                }
                if (selbtn == 3) {
                    setupReturnScene = 2;
                    setupFromFailure = false;
                    scene = 11;
                    selbtn = 1;
                }
            }

            C2D_SceneBegin(bottom);

            if (autologin_ready) {
                char sender[200];
                strcpy(roomname, "general");
                sprintf(sender, "login|%s|%s|\njoin|general|\nhistory|1000\nmotd|\n", autologin_username, autologin_password);
			    send(sock, sender, strlen(sender), flags);
                loggingIn = true;
                scene = 5;
                selbtn = 1;
                autologin_ready = false;
            }
        }

        if (scene == 3) {
            C2D_SceneBegin(top);
            C2D_DrawRectSolid(0, 0, 0, 500, 50, C2D_Color32(0, 0, 20, 255));
            C2D_DrawRectSolid(0, 50, 0, 500, 50, btncolor(1));
            C2D_DrawRectSolid(0, 100, 0, 500, 50, btncolor(2));
            C2D_DrawRectSolid(0, 150, 0, 500, 50, btncolor(3));
            C2D_DrawRectSolid(0, 200, 0, 500, 50, btncolor(4));

            DrawText("Sign In", 170, 15, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Username", 162, 65, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Password", 162, 115, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Login", 168, 165, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Go Back", 163, 215, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);

            C2D_SceneBegin(bottom);
            switch (selbtn) {
                case 1:
                    DrawText("Username", 120, 50, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    DrawText("Enter your account's username.", 50, 70, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    break;
                case 2:
                    DrawText("Password", 120, 50, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    DrawText("Enter your account's password.", 50, 70, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    break;
                case 3:
                    DrawText("Login", 140, 50, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    DrawText("Log in using the details you provided.", 30, 70, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    break;
            }

            if (hidKeysDown() & KEY_DOWN) {
                selbtn++;
            }
            if (hidKeysDown() & KEY_UP) {
                selbtn--;
            }

            if (selbtn < 1) {
                selbtn = 4;
            }
            if (selbtn > 4) {
                selbtn = 1;
            }

            if (hidKeysDown() & KEY_A) {
                if (selbtn == 4) {
                    scene = 2;
                }
            }
        }

        if (scene == 4) {
            C2D_SceneBegin(top);
            C2D_DrawRectSolid(0, 0, 0, 500, 50, C2D_Color32(0, 0, 20, 255));
            C2D_DrawRectSolid(0, 50, 0, 500, 50, btncolor(1));
            C2D_DrawRectSolid(0, 100, 0, 500, 50, btncolor(2));
            C2D_DrawRectSolid(0, 150, 0, 500, 50, btncolor(3));
            C2D_DrawRectSolid(0, 200, 0, 500, 50, btncolor(4));

            DrawText("Register", 165, 15, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Username", 162, 65, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Password", 162, 115, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Register", 162, 165, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Go Back", 163, 215, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);

            C2D_SceneBegin(bottom);
            switch (selbtn) {
                case 1:
                    DrawText("Username", 120, 50, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    DrawText("Enter a username.", 85, 70, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    break;
                case 2:
                    DrawText("Password", 120, 50, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    DrawText("Enter a password.", 85, 70, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    break;
                case 3:
                    DrawText("Register", 125, 50, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    DrawText("Sign up using the details you provided.", 15, 70, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);
                    break;
            }

            if (hidKeysDown() & KEY_DOWN) {
                selbtn++;
            }
            if (hidKeysDown() & KEY_UP) {
                selbtn--;
            }

            if (selbtn < 1) {
                selbtn = 4;
            }
            if (selbtn > 4) {
                selbtn = 1;
            }

            if (hidKeysDown() & KEY_A) {
                if (selbtn == 4) {
                    scene = 2;
                }
            }
        }

        if (scene == 5) {
            C2D_SceneBegin(top);
            C2D_DrawRectSolid(0, 0, 0, 500, 50, C2D_Color32(0, 0, 20, 255));
            C2D_DrawRectSolid(0, 50, 0, 500, 50, btncolor(1));
            C2D_DrawRectSolid(0, 100, 0, 500, 50, btncolor(2));
            C2D_DrawRectSolid(0, 150, 0, 500, 50, btncolor(3));
            C2D_DrawRectSolid(0, 200, 0, 500, 50, btncolor(4));

            DrawText("Main Menu", 158, 15, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Chat", 174, 65, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Themes", 165, 115, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Settings", 163, 165, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Rules", 174, 215, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);

            if (hidKeysDown() & KEY_DOWN) {
                selbtn++;
            }
            if (hidKeysDown() & KEY_UP) {
                selbtn--;
            }

            if (selbtn < 1) {
                selbtn = 4;
            }
            if (selbtn > 4) {
                selbtn = 1;
            }

            C2D_SceneBegin(bottom);

            if (motd)
                DrawText(motd, 5, 5, 0, 0.6, 0.6, themes[currentTheme].textcolor, true);

            if (hidKeysDown() & KEY_A) {
                if (selbtn == 1) {
                    scene = 7;
                    selbtn = 0;
                }
                else if (selbtn == 2) {
                    scene = 6;
                    selbtn = currentTheme;
                }
                else if (selbtn == 3) {
                    scene = 8;
                    selbtn = -1;
                }
                else if (selbtn == 4) {
                    rules[0] = '\0';
                    rulesload = false;
                    chatscroll = 0;
                    send(sock, "rules|\n", strlen("rules|\n"), flags);
                    scene = 12;
                }
            }
        }

        if (scene == 6) {
            C2D_SceneBegin(top);

            int menuscroll = 0;
            menuscroll = 50 * selbtn;

            for (int i = 0; i < themeCount; i++) {
                C2D_DrawRectSolid(0, 50 * i - menuscroll, 0, 500, 50, btncolor(i));

                if (i != 0) {
                    DrawText(themes[i].name, 5, 50 * i + 15 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
                } else {
                    DrawText(themes[i].name, 5, 15 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
                }
            }

            if (hidKeysDown() & KEY_DOWN) {
                selbtn++;
            }
            if (hidKeysDown() & KEY_UP) {
                selbtn--;
            }

            if (selbtn < 0) {
                selbtn = themeCount - 1;
            }
            if (selbtn > themeCount - 1) {
                selbtn = 1;
            }

            C2D_SceneBegin(bottom);
            DrawText(": Select\n: Navigate\n: Return to menu", 5, 5, 0, 0.5, 0.5, themes[currentTheme].textcolor, true);

            if (hidKeysDown() & KEY_A) {
                currentTheme = selbtn;
                writeConfig();
            }
            if (hidKeysDown() & KEY_B) {
                scene = 5;
                selbtn = 1;
            }
        }

        if (scene == 8) {
            C2D_SceneBegin(top);

            int menuscroll = 50 * (selbtn == -1 ? 1 : selbtn);

            C2D_DrawRectSolid(0, 0 - menuscroll, 0, 500, 50, C2D_Color32(0, 0, 20, 255));
            C2D_DrawRectSolid(0, 50 - menuscroll, 0, 500, 50, btncolor(1));
            C2D_DrawRectSolid(0, 100 - menuscroll, 0, 500, 50, btncolor(2));
            C2D_DrawRectSolid(0, 150 - menuscroll, 0, 500, 50, btncolor(3));
            C2D_DrawRectSolid(0, 200 - menuscroll, 0, 500, 50, btncolor(4));

            DrawText("Settings", 155, 15 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            if (autologin_enabled == 1) {
                DrawText("Autologin: ON", 5, 65 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            } else {
                DrawText("Autologin: OFF", 5, 65 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            }
            DrawText("Information", 5, 115 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Log Out", 5, 165 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Server IP", 5, 215 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);

            C2D_SceneBegin(bottom);

            DrawText(": Select\n: Navigate\n: Return to menu", 5, 5, 0, 0.5, 0.5, themes[currentTheme].textcolor, true);

            if (selbtn == -1) {
                selbtn = 1;
            } else {
                if (hidKeysDown() & KEY_DOWN) selbtn++;
                if (hidKeysDown() & KEY_UP) selbtn--;

                if (selbtn < 1) selbtn = 4;
                if (selbtn > 4) selbtn = 1;

                if (hidKeysDown() & KEY_A) {
                    if (selbtn == 1) {
                        autologin_enabled = !autologin_enabled;
                    }
                    if (selbtn == 2) {
                        scene = 9;
                        selbtn = 1;
                    }
                    if (selbtn == 3) {
                        scene = 2;
                    }
                    if (selbtn == 4) {
                        setupReturnScene = 8;
                        setupFromFailure = false;
                        scene = 11;
                        selbtn = 1;
                    }
                }
                if (hidKeysDown() & KEY_B) {
                    scene = 5;
                }
                if (hidKeysDown() & KEY_X) {
                    *(int*)0 = 0;
                }
            }
        }

        if (scene == 9) {
            C2D_SceneBegin(top);

            int menuscroll = 50 * selbtn;

            C2D_DrawRectSolid(0, 0 - menuscroll, 0, 500, 50, C2D_Color32(0, 0, 20, 255));
            C2D_DrawRectSolid(0, 50 - menuscroll, 0, 500, 50, btncolor(1));
            C2D_DrawRectSolid(0, 100 - menuscroll, 0, 500, 50, btncolor(2));
            C2D_DrawRectSolid(0, 150 - menuscroll, 0, 500, 50, btncolor(3));
            C2D_DrawRectSolid(0, 200 - menuscroll, 0, 500, 50, btncolor(4));
            C2D_DrawRectSolid(0, 250 - menuscroll, 0, 500, 50, btncolor(5));

            DrawText("Information", 155, 15 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Client Version: v7.4", 5, 65 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Publish Date: 23/12/2026", 5, 115 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Originally Developed by Virtualle + Startendo", 5, 165 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Forked by googtendo", 5, 215 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);
            DrawText("Server Protocol: v7", 5, 265 - menuscroll, 0, 0.6, 0.6, themes[currentTheme].textcolorinvert, true);

            if (hidKeysDown() & KEY_DOWN) {
                selbtn++;
            }
            if (hidKeysDown() & KEY_UP) {
                selbtn--;
            }
            if (selbtn < 1) {
                selbtn = 5;
            }
            if (selbtn > 5) {
                selbtn = 1;
            }

            C2D_SceneBegin(bottom);

            DrawText(": Navigate\n: Return to menu", 5, 5, 0, 0.5, 0.5, themes[currentTheme].textcolor, true);

            if (hidKeysDown() & KEY_B) {
                scene = 8;
            }
        }
        if (scene == 10) {
            u32 keys = hidKeysDown();

            if ((keys & KEY_DOWN) && browserCount > 0) {
                browserSelected++;
                if (browserSelected >= browserCount)
                    browserSelected = 0;
            }

            if ((keys & KEY_UP) && browserCount > 0) {
                browserSelected--;
                if (browserSelected < 0)
                    browserSelected = browserCount - 1;
            }

            if (browserSelected < browserOffset)
                browserOffset = browserSelected;

            if (browserSelected >= browserOffset + BROWSER_ROWS)
                browserOffset = browserSelected - BROWSER_ROWS + 1;

            if (keys & KEY_B) {
                if (!strcmp(browserPath, "sdmc:/")) {
                    scene = 1;
                } else {
                    browserParent();
                    loadBrowserDirectory();
                }
            }

            if (((keys & KEY_A) && browserCount > 0) || autoUploadPath[0]) {
                BrowserEntry *entry = NULL;

                char selectedPath[800];
                if (autoUploadPath[0]) {
                    snprintf(selectedPath, sizeof(selectedPath), "%s", autoUploadPath);
                    autoUploadPath[0] = '\0';
                } else {
                    entry = &browserEntries[browserSelected];
                    snprintf(selectedPath, sizeof(selectedPath), "%s%s%s", browserPath, strcmp(browserPath, "sdmc:/") ? "/" : "", entry->name);
                }
                if (entry && entry->isDir) {
                    if (strlen(selectedPath) < sizeof(browserPath)) {
                        strcpy(browserPath, selectedPath);
                        loadBrowserDirectory();
                    }
                } else {
                    const char *extension = strrchr(selectedPath, '.');
                    const char *contentType = NULL;

                    if (extension && !strcasecmp(extension, ".png"))
                        contentType = "image/png";
                    else if (extension &&
                        (!strcasecmp(extension, ".jpg") || !strcasecmp(extension, ".jpeg")))
                        contentType = "image/jpeg";

                    FILE *file = fopen(selectedPath, "rb");

                        if (!file) {
                            show_error("couldnt open image.");
                        } else {
                            fseek(file, 0, SEEK_END);
                            long fileSize = ftell(file);
                            rewind(file);

                            if (fileSize > 1024 * 1024) {
                                show_error("image must be below or at 1 MB.");
                                fclose(file);
                            } else {
                                unsigned char *imageData = malloc(fileSize);

                                if (!imageData) {
                                    show_error("not enough memory.");
                                    fclose(file);
                                } else if (fread(imageData, 1, fileSize, file) !=
                                    (size_t)fileSize) {
                                    show_error("Could not read image.");
                                free(imageData);
                                fclose(file);
                                } else {
                                    fclose(file);

                                    const char *login = username[0]
                                    ? username : autologin_username;
                                    const char *passwd = username[0]
                                    ? password : autologin_password;

                                    char encodedLogin[96];
                                    char encodedPassword[96];
                                    char authHeader[256];
                                    char uploadURL[256];

                                    encode(encodedLogin, login, sizeof(encodedLogin));
                                    encode(encodedPassword, passwd, sizeof(encodedPassword));
                                    snprintf(authHeader, sizeof(authHeader),
                                             "V7 %s|%s|", encodedLogin, encodedPassword);

                                    snprintf(uploadURL, sizeof(uploadURL),
                                             "http://%s:7080/embeds", serverIP);
                                        httpcContext context;
                                        char response[128] = {0};
                                        u32 status = 0;
                                        u32 downloaded = 0;

                                        Result result = httpcOpenContext(
                                            &context, HTTPC_METHOD_POST, uploadURL, 0
                                        );

                                        if (R_FAILED(result)) {
                                            show_error("couldn't open image upload request.");
                                        } else {
                                            bool requestStarted = false;
                                            bool responseRead = false;

                                            result = httpcAddRequestHeaderField(
                                                &context, "Authorization", authHeader
                                            );

                                            if (R_SUCCEEDED(result))
                                                result = httpcAddRequestHeaderField(
                                                    &context, "Content-Type", contentType
                                                );

                                            if (R_SUCCEEDED(result))
                                                result = httpcAddPostDataRaw(
                                                    &context, (const u32 *)imageData, (u32)fileSize
                                                );

                                            if (R_SUCCEEDED(result))
                                                result = httpcBeginRequest(&context);

                                            if (R_FAILED(result)) {
                                                show_error("image upload request failed.");
                                            } else {
                                                requestStarted = true;

                                                if (R_FAILED(httpcGetResponseStatusCode(&context, &status))) {
                                                    show_error("couldn't get upload response.");
                                                } else {
                                                    result = httpcDownloadData(
                                                        &context, (u8 *)response,
                                                                               sizeof(response) - 1, &downloaded
                                                    );

                                                    if (result == HTTPC_RESULTCODE_DOWNLOADPENDING) {
                                                        show_error("server response was too large.");
                                                    } else if (R_FAILED(result)) {
                                                        show_error("couldn't read upload response.");
                                                    } else {
                                                        responseRead = true;
                                                        response[downloaded] = '\0';

                                                        if (status != 200) {
                                                            switch (status) {
                                                                case 400:
                                                                    show_error("invalid image or image too large");
                                                                    break;
                                                                case 401:
                                                                    show_error("invalid login");
                                                                    break;
                                                                case 403:
                                                                    show_error("upload failed, banned or muted");
                                                                    break;
                                                                case 500:
                                                                    show_error("server failed to process image");
                                                                    break;
                                                                default:
                                                                    show_error("image upload failed");
                                                                    break;
                                                            }
                                                        } else {
                                                            while (downloaded > 0 &&
                                                                (response[downloaded - 1] == '\n' ||
                                                                response[downloaded - 1] == '\r')) {
                                                                response[--downloaded] = '\0';
                                                                }

                                                                if (downloaded == 0) {
                                                                    show_error("empty embed id was returned");
                                                                } else {
                                                                    char embedURL[512];
                                                                    char encodedURL[1100];
                                                                    char message[1200];

                                                                    snprintf(embedURL, sizeof(embedURL),
                                                                             "http://%s:7080/embeds/%s",
                                                                             serverIP, response);

                                                                    encode(encodedURL, embedURL, sizeof(encodedURL));

                                                                    snprintf(message, sizeof(message),
                                                                             "msg|%s|\n", encodedURL);

                                                                    send(sock, message, strlen(message), 0);
                                                                    scene = 1;
                                                                }
                                                        }
                                                    }
                                                }
                                            }

                                            if (requestStarted && !responseRead)
                                                httpcCancelConnection(&context);

                                            httpcCloseContext(&context);
                                        }
                                        free(imageData);
                                    }
                            }
                        }
                    }
                }

            if (scene == 10) {
                C2D_SceneBegin(top);

                DrawText("select an image", 5, 2, 0, 0.65, 0.65,
                         themes[currentTheme].textcolor, false);

                DrawText(browserPath, 5, 22, 0, 0.42, 0.42,
                         themes[currentTheme].textcolor, false);

                for (int i = browserOffset;
                     i < browserCount && i < browserOffset + BROWSER_ROWS;
                i++) {
                    float y = 48 + (i - browserOffset) * 23;
                    if (i == browserSelected) {
                        C2D_DrawRectSolid(0, y - 2, 0, 400, 22,
                            themes[currentTheme].selbtncolor);
                    }
                    char label[280];
                    const char *icon = browserEntries[i].isDir ? "" : "";
                    snprintf(label, sizeof(label), "%s %s",
                             icon, browserEntries[i].name);
                    DrawText(label, 6, y, 0, 0.48, 0.48,
                             i == browserSelected
                             ? themes[currentTheme].textcolorinvert
                             : themes[currentTheme].textcolor,
                             false);
                }
                C2D_SceneBegin(bottom);
                DrawText(" Open\n Navigate\n Back",
                         5, 5, 0, 0.5, 0.5,
                         themes[currentTheme].textcolor, true);
            }
        }

        if (scene == 13) {
            C2D_SceneBegin(bottom);
            C2D_DrawRectSolid(0, 0, 0, 320, 240, C2D_Color32(255, 255, 255, 255));
            u32 black = C2D_Color32(0, 0, 0, 255);
            for (int i = 0; i < drawLineCount; i++) {
                u32 colour = drawLines[i].blu ? C2D_Color32(0, 0, 255, 255) : black;
                if (drawLines[i].x0 == drawLines[i].x1 && drawLines[i].y0 == drawLines[i].y1) {
                    C2D_DrawRectSolid(drawLines[i].x0 - 2, drawLines[i].y0 - 2, 0, 5, 5, colour);
                } else {
                    C2D_DrawLine(drawLines[i].x0, drawLines[i].y0, colour, drawLines[i].x1, drawLines[i].y1, colour, 4.0f, 0);
                }
            }
        }

        if (motdFrameCounter >= 3600) {
            send(sock, "motd|\n", strlen("motd|\n"), flags);
            motdFrameCounter = 0;
        }

        motdFrameCounter++;


		u32 kDown = hidKeysDown();
		if (kDown & KEY_START)
			break;

        C3D_FrameEnd(0);
	}
    if (embedT) {
        threadJoin(embedT, U64_MAX);
        threadFree(embedT);
        embedT = NULL;
    }
    curl_global_cleanup();

	exclusiveModeExit();
    httpcExit();
    if (bgmload) {
        cwavStop(&bgm, -1, -1);
        cwavFileFree(&bgm);
        bgmload = false;
    }
    if (pregnateload) {
        cwavStop(&veritypregnate, -1, -1);
        cwavFileFree(&veritypregnate);
    }
    ndspExit();
    romfsExit();
	gfxExit();
    writeConfig();
    fsExit();
    if (frdReady) {
        if (frdLoggedIn) {
            friendstatus(NULL);
            FRD_Logout();
        }
        frdExit();
    }
    if (sock >= 0)
        closesocket(sock);
}
