/* Copyright (c) 2026 hors<horsicq@gmail.com>
 * SPDX-License-Identifier: MIT
 *
 * TARX2 is a QNX transport with a fixed Blowfish key.  Its clear header is
 * followed by ECB-encrypted Gzip data; the Gzip payload is an ordinary TAR.
 */

#include "xxfclib/algo/tarx/xx_tarx2.h"

#include "xxfclib/formats/archive/gz/xx_gz.h"
#include "xxfclib/memory/xx_memory.h"
#include "xxfclib/global/xx_global.h"

#include <limits.h>
#include <string.h>
#include "xxfclib/data/xx_data.h"

#define XX_TARX2_P_WORDS 18U
#define XX_TARX2_SBOX_COUNT 4U
#define XX_TARX2_SBOX_WORDS 256U
#define XX_TARX2_MAX_INPUT_SIZE (INT64_C(1024) * INT64_C(1024) * INT64_C(1024))

typedef struct xx_tarx2_cipher_s {
    uint32_t p[XX_TARX2_P_WORDS];
    uint32_t s[XX_TARX2_SBOX_COUNT][XX_TARX2_SBOX_WORDS];
} xx_tarx2_cipher;

typedef struct xx_tarx2_filter_s {
    xx_io_device device;
    xx_io_device *source;
    int64_t data_offset;
    int64_t size;
    int64_t position;
    uint8_t *encrypted;
    size_t capacity;
    size_t io_capacity;
    bool failed; /* the last read ran into an error of the source */
} xx_tarx2_filter;

typedef struct xx_tarx2_count_sink_s {
    xx_io_device device;
    xx_io_device *target;
    int64_t written;
    size_t io_capacity;
    bool failed;
} xx_tarx2_count_sink;

/* What Blowfish's key schedule makes of the fixed key: the P words, and the
 * standard S-boxes (fraction digits of pi from word 18 on) after the schedule
 * ran over them with these P words. */
static const xx_tarx2_cipher xx_tarx2_state = {
    {0xe2ecd94dU, 0x18ec84a8U, 0xa919d08dU, 0x1813ebb9U, 0x553fabe1U, 0x9e1d2471U, 0x00436f8dU, 0x2db9c225U, 0x9e8544e2U, 0x8b94ff80U, 0xac045aafU, 0x7552e074U,
     0xd451a2b5U, 0x3a67c818U, 0x83883c85U, 0x99f7318fU, 0x471e2d14U, 0xf009e778U},
    {{0x80cbd9dfU, 0x9f476f95U, 0x331069feU, 0x96548af2U, 0x2bcc96c8U, 0xedc39fc9U, 0x80b18f05U, 0x82e3a2eaU, 0x8d6f9e98U, 0x3437d04fU, 0x71c66465U, 0x8a123a48U,
      0x76ad5559U, 0x52679fd3U, 0xd5ed2992U, 0x7d17a810U, 0x82d829c5U, 0xe4f4e078U, 0x671bc5d5U, 0xe1a10d11U, 0x2afbb821U, 0x7e96a53dU, 0x481e316fU, 0xa18bee64U,
      0x0dacd930U, 0x296325e7U, 0x2793e1eaU, 0x0a42a0c8U, 0x869e9955U, 0x84c46f0cU, 0xa3d1e227U, 0x2019a0e7U, 0x7e2f53d3U, 0xa17aae9aU, 0x2e4e2175U, 0x331149e3U,
      0xb13ca685U, 0x4fcbdf88U, 0x67a04552U, 0x2b43ba33U, 0x50ad9a4fU, 0x590f2eb2U, 0xcf191048U, 0x23530ef4U, 0x6612830fU, 0xf81674c5U, 0x0bebd0a7U, 0xd7e0cb2bU,
      0x4fcb9d09U, 0x4eabc634U, 0x9796f1a1U, 0xc1d2b0fcU, 0xdf4aed54U, 0xabbca700U, 0xbe838130U, 0x36fe73daU, 0x69f0429dU, 0x00334ebbU, 0x0e705093U, 0x11767c12U,
      0x57e202f0U, 0x9afedbcbU, 0xdb5673d7U, 0x02825618U, 0x5dc30aa9U, 0x1495d96bU, 0x8fa882f5U, 0x2288b3a6U, 0x334948fcU, 0x9c769f68U, 0x2318d25aU, 0xaf27215aU,
      0x7e67a91eU, 0xb1809a4eU, 0x9f9f57c1U, 0x1b13f8d5U, 0xfe9d224cU, 0x4d956a1aU, 0x3c4d638aU, 0x450e1974U, 0x8471a0cfU, 0x51da4268U, 0xba6b11f1U, 0x548306e5U,
      0xf6e6f048U, 0x8955910aU, 0x6befc5b9U, 0x94bc7eb7U, 0x044ad06dU, 0xcc13a8b2U, 0x6ed20309U, 0x7ad3b895U, 0x862a119eU, 0x3f14274dU, 0xf2bc7c55U, 0x4ba46279U,
      0x22a8d46aU, 0x901306dfU, 0xeb6f2d6bU, 0xb442c64eU, 0x1d9e9e82U, 0x92f5d381U, 0x828058f1U, 0x25da35e0U, 0x29dfcca6U, 0x56f831f5U, 0x087e1245U, 0xeb4b4f9cU,
      0xbe748361U, 0x32368948U, 0x7406f102U, 0x7afdf75fU, 0x09bd4e86U, 0xe4f129d3U, 0xcae140aaU, 0xa5897152U, 0x31bb4a78U, 0x550263c1U, 0x5041e116U, 0xd62fdaf4U,
      0x78b74976U, 0x5d1be022U, 0x9e52e314U, 0x16e0f38dU, 0x6dcf07b4U, 0x4cf26ac2U, 0x68721101U, 0x0adf4e17U, 0x97902a85U, 0x09f8e8feU, 0xddf3ff91U, 0x1381da12U,
      0xa6bfe939U, 0x015b1549U, 0x7cab5a39U, 0x7dcec347U, 0x9fc3bb2bU, 0x35164dc9U, 0xce59b006U, 0xd661ed20U, 0x49263b9eU, 0x8b486514U, 0x54573912U, 0x38ae1c7dU,
      0x9a52868aU, 0xc9d38adeU, 0xd263c875U, 0x09393bb3U, 0xe3a8e435U, 0xf80e66d2U, 0x9e7c835bU, 0x4ee2f0e3U, 0x098fc0bdU, 0x2a02564fU, 0xe668a835U, 0x40a7b168U,
      0x6fab4a12U, 0x4a49f914U, 0x0c7ebc50U, 0x0cbdbf03U, 0x470daf04U, 0x2ec90b60U, 0x7f77124bU, 0x06458e12U, 0xc4015eb5U, 0x6805797cU, 0x6412329eU, 0x2a79475fU,
      0x13b21d30U, 0x07c4125cU, 0xecc0ecd8U, 0x6edfb3b8U, 0x5a8bcc66U, 0x19b68921U, 0x0784c5ecU, 0xf2ad90b4U, 0x3eaa440fU, 0x80560d77U, 0x4d11d4ffU, 0xeefd13e0U,
      0xef277875U, 0x2ebb9b3cU, 0x82c426deU, 0xce443089U, 0x1825b1ffU, 0x46006877U, 0x10149331U, 0x9e38fd85U, 0xdcfcc2feU, 0xaab4fc8aU, 0x02379fd6U, 0xbb6867a7U,
      0xcf86e66aU, 0x8d1981d1U, 0xa4c6e69dU, 0x46be74cbU, 0xc70d26d1U, 0xa173f405U, 0xc8bb3049U, 0xa53243fbU, 0x9d0e3c42U, 0x3f537a6fU, 0x1c490dadU, 0x2ecac3e2U,
      0x60e6005bU, 0xdf276223U, 0xa6dd14bcU, 0x141f7c12U, 0xb909f878U, 0xfa5e4007U, 0xdcd90015U, 0xa69de719U, 0xf1c7c8fdU, 0xeabf99fdU, 0x4f542b09U, 0x93e573caU,
      0x668108f0U, 0x85a9be39U, 0x6eed189fU, 0x5dfb560aU, 0xe06565bcU, 0xa86a49ebU, 0x2cdf09a5U, 0x947f19b9U, 0xe43c6ef4U, 0x6c3f14b3U, 0xcab30226U, 0x84d82c47U,
      0x81cd070dU, 0xc4d25b98U, 0x7e039120U, 0x033a3ee4U, 0xadc9907bU, 0x5dd944b6U, 0xd8b27b55U, 0x9293ca51U, 0xf2b58210U, 0x78c55404U, 0x5bc98560U, 0x7ade57ffU,
      0xdff01fc1U, 0x96ac4ea0U, 0x5cb84cfaU, 0x2672dee3U, 0x09b9afc8U, 0xe05f53a0U, 0xcf75acbcU, 0xca019891U, 0x2ceb30f9U, 0x1c6d34b6U, 0xb2411ee2U, 0xd512ec99U,
      0x99b37b84U, 0xc8d6aa08U, 0x5edaed1eU, 0x577415f1U},
     {0x7c30714bU, 0xb738e812U, 0x7a4abe15U, 0xfd4afdddU, 0x62064b6dU, 0xab2f7771U, 0xe0afcc96U, 0xb3e519b6U, 0x59d3febaU, 0x98652ddbU, 0x56140528U, 0x65427b19U,
      0x934e2fb0U, 0xb3b1681fU, 0xd61553eaU, 0x626941e9U, 0x2f635321U, 0x8e1d4beeU, 0xc547d1e0U, 0xc2728b49U, 0x554eda07U, 0x2967aad1U, 0xa4399bd9U, 0x80d233eaU,
      0x9bbe7c52U, 0xdff1881aU, 0x50dff49eU, 0x2c739f7cU, 0x2b7ce0baU, 0x7a280c0fU, 0x2de21e6cU, 0xe0a47b83U, 0x5aadde55U, 0xde7750cfU, 0x1f9c8ebdU, 0xa6b42290U,
      0x5c058df2U, 0x4bc8f663U, 0x27f2ff37U, 0x672736d0U, 0x20d8975fU, 0x58c94eb4U, 0x8aec0bbeU, 0x112359c9U, 0x9b81067cU, 0x34baae38U, 0x37be49f9U, 0xb524e77fU,
      0xaa14128cU, 0x53f91e00U, 0x65820220U, 0xb5a4544bU, 0x229f43c3U, 0x5c847062U, 0xfdd16a5eU, 0x1c9048fbU, 0x8690ff98U, 0xa33ffc5fU, 0x88c51f50U, 0xf7b5b187U,
      0x2db359beU, 0xe7b4bee0U, 0x5a89dfb6U, 0x71c1337fU, 0x07a32094U, 0x2f02e09dU, 0x4374bba1U, 0x9e7dfc17U, 0xf57bbab2U, 0xc2253687U, 0x4c19e788U, 0x72aae72aU,
      0x1b1c2c40U, 0xb1d151b1U, 0x9a9c4ad4U, 0x6c50165dU, 0x6af72b37U, 0xab1006c0U, 0x872060b2U, 0xd1e78ceaU, 0xfc796e23U, 0x0367dc00U, 0x0b7431aeU, 0x59ec451eU,
      0x3d989e5eU, 0x701edffeU, 0x8ba78265U, 0xfcee8c59U, 0x652d4d76U, 0x86075ee0U, 0xd9323a9aU, 0x82b36a0cU, 0xd948cfb7U, 0x6479e109U, 0xebc8856bU, 0xfdda3457U,
      0x9891294bU, 0xdecdedf7U, 0x6e203705U, 0xdce3ad05U, 0x4bacd514U, 0xf9ea28c9U, 0xb7796142U, 0x18b4d50cU, 0xb0818450U, 0xbe46278eU, 0x8708d8c6U, 0xa3863b25U,
      0x42802c8dU, 0x5f93c3c1U, 0x82cefccbU, 0x47443a08U, 0x00a027c5U, 0x504a8aa3U, 0x9526a474U, 0x154a3f0eU, 0x64e7edb3U, 0x4115a6a5U, 0x820bbe78U, 0x4a1544adU,
      0x1c91e380U, 0xaf5d99f0U, 0x474e861eU, 0x5c0a1c52U, 0x6f911ddcU, 0xe8f18946U, 0x2027f5e7U, 0x55bb1151U, 0x2c120db6U, 0x3016c27bU, 0xe1e224dbU, 0x3b7c2fb8U,
      0x3f78d503U, 0xc494bbcaU, 0xe0445543U, 0x02f61d6eU, 0xdb9a3890U, 0x2bc02fc6U, 0x5a004eb9U, 0x0501f704U, 0x8e2bfaecU, 0xc06e9c1bU, 0x6ceb88a1U, 0x2d5d9ac3U,
      0xc2510e6aU, 0x854d93c1U, 0xc9a8b233U, 0x35768ae2U, 0x46f402d7U, 0x18cf97bdU, 0xe6b0be4fU, 0xa4b9c023U, 0xa78113c0U, 0x56c57cccU, 0xead9e935U, 0x359fda59U,
      0x950eb963U, 0x66231dbdU, 0xe96e08c0U, 0x2b847e71U, 0x95b65627U, 0x8e0d76c2U, 0xe7fcfafeU, 0x1305d71cU, 0x8ec9be2bU, 0x00e962adU, 0x66fac1eeU, 0xe82efe42U,
      0x9a39f2e3U, 0xc7b31fdaU, 0xde0145d0U, 0x9ff1b1d2U, 0x45c260dfU, 0xb2653641U, 0xae75ada1U, 0xc0d22ffdU, 0x81a34c55U, 0xc5a5a977U, 0xe0f61c7eU, 0xd7cf78e2U,
      0xafa0910aU, 0x11709091U, 0x64121a8dU, 0xa3555cb6U, 0xd580928eU, 0xacfe1b89U, 0x61fb1df4U, 0x8b5008ccU, 0xdfbc78b7U, 0xf552f8dbU, 0xa6ed4511U, 0x0128fbc1U,
      0xfa582280U, 0xf80ed3a7U, 0xc13a2237U, 0x45606a4bU, 0x0136e31dU, 0xe7722dcdU, 0x0a60d73eU, 0x574ec3e6U, 0x4d0d30d6U, 0x778f2758U, 0xa95d3ae5U, 0xcf11d983U,
      0x64afec15U, 0x0feb6b37U, 0xf8a35d96U, 0x91e34f09U, 0xde2b7e32U, 0x83af81e2U, 0x29563de8U, 0x902409f0U, 0xe59d5951U, 0x123faca1U, 0x49eb8e0aU, 0xf80bfb5fU,
      0x271ec34fU, 0x56827a5bU, 0x834f2984U, 0x25ff44b0U, 0xb259ab13U, 0xd4339508U, 0x2ea07a04U, 0x7f19c0fbU, 0xb83ebbacU, 0xa45782d7U, 0xcf1e79b8U, 0xdcc74693U,
      0x02fe7963U, 0x9360e976U, 0xc0df7adaU, 0xc065b790U, 0x476af0b6U, 0x449edb3bU, 0x53b33cebU, 0xc27f9ba5U, 0x19494ed1U, 0xbb173e5dU, 0xd71fbc39U, 0xaef6bdf9U,
      0x2a397da3U, 0x64f75b29U, 0xc389bf49U, 0xd94379beU, 0xe9a86988U, 0x7e3dc34cU, 0xfcbe5fd6U, 0xbd7c5252U, 0x83749101U, 0x000f2672U, 0x1da8122fU, 0x782064c0U,
      0x8fae5789U, 0xf11bbe51U, 0xd4062ae8U, 0x92357dcbU},
     {0xbc921408U, 0x1744baefU, 0xe9615b5aU, 0x2426bc6fU, 0xe5b9220fU, 0xed886094U, 0x6973b5cfU, 0x6d0ff533U, 0x444e9b3dU, 0x38bd81eaU, 0xf4e5c6a0U, 0xd75de08dU,
      0xcb9743aeU, 0x8503beeeU, 0x67ff455fU, 0x2bf3a376U, 0xd470c65bU, 0x72d5d628U, 0x6e8f25aaU, 0xdb72b842U, 0x5c3fdfb7U, 0x853e798cU, 0xf702e3a4U, 0x815f31ecU,
      0xe9935306U, 0xa0d75940U, 0x3565ac72U, 0xed4bd4d0U, 0xeb7632fbU, 0x1e35093bU, 0x057ae2cdU, 0x048ec9d6U, 0x1a0921b9U, 0x72f7b01aU, 0xfe935ad0U, 0x08002f8fU,
      0x20ae4160U, 0x638aaf5dU, 0x1b7c23edU, 0x6ffe0ba1U, 0xf5fc0ca5U, 0xc04b080bU, 0xc6b608c5U, 0x9a97a199U, 0x722397dfU, 0xf2db9618U, 0x968053bcU, 0xd28c306dU,
      0xcbc756afU, 0x9616c56bU, 0x0ed77052U, 0x09631fd1U, 0x061153c5U, 0x7121d082U, 0x09b7ec6dU, 0x27ebdf0dU, 0xfb8ea723U, 0xda803805U, 0x1db4fa94U, 0x57859c20U,
      0x5c7f430dU, 0xa113cb20U, 0x1a92d73bU, 0x5ce5b3d2U, 0x9baf9486U, 0xe875a16cU, 0xce41cd13U, 0x5f22a344U, 0xfcf17a7cU, 0xa2bb25a6U, 0x08961f3bU, 0x7de3e1f0U,
      0xeeb6a7b9U, 0x107044ecU, 0x32fd1681U, 0xa2b8879cU, 0xcaaad407U, 0xa03c1059U, 0x2e9f6c58U, 0x9648dc5eU, 0xca08dcf3U, 0xd86931faU, 0x0e4ac2abU, 0x8922deb2U,
      0xf989d538U, 0xeda79b1dU, 0x32df1d43U, 0xc01e1e70U, 0xaa50ae88U, 0x640884b3U, 0xcace6c41U, 0xd9b44a8fU, 0x86f306b4U, 0x60b7260cU, 0x36916d92U, 0x354488a1U,
      0x073c2a37U, 0x3e72d05eU, 0xf90e3853U, 0xe8d4e90bU, 0xe88af259U, 0xbd3efed5U, 0x2896ab5fU, 0x2d03ee52U, 0x878fea3aU, 0xdd214c4eU, 0x0d4bdc40U, 0x3044ef9dU,
      0x70ef6aa0U, 0xb968092bU, 0x40954f03U, 0x43128655U, 0xdf999378U, 0x6e46eff4U, 0x24b725b7U, 0xd47a72fdU, 0x50283535U, 0x072eda1bU, 0x6b65e41bU, 0x36b7dc89U,
      0xc91dbc9eU, 0x24841aaaU, 0x48d8db5fU, 0xb040771eU, 0xb40d9647U, 0x09b91890U, 0xe07ca91eU, 0x7cc75502U, 0xc181635fU, 0x6773c42eU, 0x14931923U, 0x3b10c527U,
      0x19231c26U, 0xf58a86e7U, 0x4bea7a1aU, 0x73d6cdf0U, 0x84fd1554U, 0xd1ef661dU, 0xb913183bU, 0x46a90e6eU, 0x4352ea49U, 0xd36bfe79U, 0xe4a8b37bU, 0xa4135bc2U,
      0xf0cff7a8U, 0x56471a03U, 0x6064668eU, 0xf22b49f6U, 0x3c8d4483U, 0x3c9b4d74U, 0xce127840U, 0x2d71a0aeU, 0xd848b4a6U, 0x88ca7625U, 0x7482f785U, 0xb143a20aU,
      0x2fc500abU, 0x00eb9460U, 0xcb1d8fa5U, 0x9b04421dU, 0x5e68aa2fU, 0xcd32be23U, 0x395de34aU, 0xf8bd0d9bU, 0x83316622U, 0x5f7be965U, 0x17583457U, 0xcc1b4c6dU,
      0xb95bda8fU, 0x0e1cd372U, 0xb1d908d1U, 0x6c881258U, 0x8de08ce3U, 0x4da17ef2U, 0xe5f093d3U, 0xfed9060eU, 0x530f4cf9U, 0x13722d58U, 0xda2c24d8U, 0x6313897fU,
      0xf4dc2b38U, 0x17b9d5d6U, 0xeef56350U, 0x1257cde0U, 0x22a144a1U, 0xf164e3c6U, 0x477f1666U, 0xff020b9fU, 0x1250b173U, 0x2c8319f0U, 0xc6d285c0U, 0x9f1ee73dU,
      0xf56ffda8U, 0xbe38847bU, 0x59669c7dU, 0xb1e61f29U, 0xd9b39112U, 0x7a3221ecU, 0xd3816e0aU, 0x2834c10eU, 0x0c56e7bfU, 0xa7ce2351U, 0xa4994ab4U, 0x807af4a6U,
      0x03af026cU, 0x800ef03aU, 0x206520faU, 0xd30d3659U, 0x12229e5eU, 0xda7ea1cbU, 0x73abfc03U, 0x92945598U, 0xebe38866U, 0x78e9c3d7U, 0xce60b36cU, 0x7aae1e7aU,
      0x5edb8129U, 0xec80b158U, 0xbba8abd3U, 0x198c26ddU, 0x5ef7c2e5U, 0x43c3a8bfU, 0x1594c20dU, 0x2759b9ccU, 0x1d8afec1U, 0xb8e8b0d0U, 0xe850a134U, 0x4f7795f8U,
      0xd9db96e0U, 0x73aa3616U, 0xa125f283U, 0x90cc324dU, 0x542e4fefU, 0xe0a94fd6U, 0x7e93e980U, 0x8e978bc3U, 0x92bee33eU, 0x9f8d0b56U, 0x3ac14a56U, 0x45ad9100U,
      0x912b0e92U, 0xd6cef9f0U, 0x662007b0U, 0x69791d53U, 0x30008481U, 0x2a561d52U, 0xa92ba534U, 0xd1034d03U, 0xb51e0d88U, 0x523ec45cU, 0x4730af60U, 0xebe574f4U,
      0xf800a399U, 0xf526154bU, 0x2ce29c44U, 0xa328e501U},
     {0x143fd173U, 0x2a4db131U, 0xde206b90U, 0xe3de3ae1U, 0xc5f19ba8U, 0xc6cccc20U, 0x35d5c88eU, 0xccee5418U, 0x3f52ef8cU, 0x36ded45eU, 0x051d967eU, 0x9c0366a2U,
      0x77a66a1fU, 0x47f04393U, 0xaf46f11eU, 0xd448d54eU, 0xf0a03b8dU, 0x09d1cef0U, 0x2d428c20U, 0xb27e0df5U, 0x14b49eb9U, 0xc5838b88U, 0x123986cfU, 0x05bea0ebU,
      0xf16eaa17U, 0x8cbfaf0bU, 0x47f51a8fU, 0x8721587bU, 0x5b1abb22U, 0xc8ce800cU, 0x05417d56U, 0xaacbf938U, 0x57e99231U, 0xa61b9026U, 0x689ae5abU, 0x984f06e9U,
      0x78f014e9U, 0x2e735b86U, 0x69d3d25dU, 0x2ff1e8cfU, 0x64471d1aU, 0x31ad3bcfU, 0x5e7f84f9U, 0x3db22721U, 0x6415e352U, 0x3a6fb68bU, 0xc012bcf3U, 0xe4dd83a7U,
      0x8de23251U, 0xd5070aa0U, 0x20e43a1cU, 0xbeb4e03fU, 0xa532de20U, 0x9eb983deU, 0xf50b568aU, 0x837b2babU, 0xe15c4fecU, 0x8af328d3U, 0xa0b026ddU, 0xbd682aa5U,
      0x2474b75cU, 0x750ccda1U, 0x30ba352dU, 0xda620e8bU, 0x3154643aU, 0xb66f81e0U, 0x30ae2864U, 0xc92e36d3U, 0xf5e32439U, 0x8d1e734eU, 0x8dc1940bU, 0x830a18f7U,
      0xb9b7fad0U, 0x459145c0U, 0xb518d7d9U, 0x430f1e4aU, 0x40a31dddU, 0x4798fd18U, 0xcd648178U, 0xd211426aU, 0x53ec736aU, 0x863179b9U, 0x2e67bf6eU, 0x0236aa33U,
      0x0e6a20a9U, 0x34ac4fe2U, 0xfd7f41f2U, 0x909ddf20U, 0x5fc64f5fU, 0x95f5a2d3U, 0xcdae46a4U, 0xcda9742eU, 0x30a40af4U, 0x969bb820U, 0x61d73b01U, 0xd0dfb946U,
      0x84210b88U, 0x99df2b3fU, 0x9e961ad6U, 0xae1cda4aU, 0x6ba3a5b0U, 0xa4a4fd55U, 0xf8209a89U, 0x94500282U, 0xa4383343U, 0x2bd82db1U, 0x8ad24064U, 0x30a962c6U,
      0x189944f6U, 0x24f39e46U, 0x4946b1cfU, 0x74328ca6U, 0x1b52b51aU, 0xbd9b74b9U, 0x2fe680a8U, 0x0719e515U, 0xcee2066aU, 0xcdde01a6U, 0xd64d0375U, 0x6bd159b6U,
      0xa49949deU, 0x354ec263U, 0x896b50c9U, 0x3d6bf653U, 0xe4331eedU, 0xa03403bcU, 0x9c739141U, 0xda79b3bfU, 0x426abd95U, 0x1b61d0f0U, 0x44cd9209U, 0x652e53d9U,
      0xa3eb0b3eU, 0x98a2a6dcU, 0x6375a665U, 0x418650c0U, 0x6abac967U, 0x5e87cb32U, 0xa7e9fb41U, 0x18e8ee13U, 0x2ab5eddfU, 0xa0243747U, 0x365e98e0U, 0xa7957885U,
      0xe9851809U, 0x57cd1cf3U, 0xa2677159U, 0xf231a2acU, 0xcc6ec650U, 0x2248b412U, 0xffa6ba45U, 0x186b74c8U, 0x01d8d151U, 0x5e8147adU, 0x4f18e4bfU, 0xbbe8477cU,
      0xf1c2f902U, 0x1967fc11U, 0xf23027b0U, 0x1756e64cU, 0xe5cc201bU, 0xbee1fb00U, 0x94fd93abU, 0xde2154b9U, 0xb720518bU, 0x11103e18U, 0x3bb93a62U, 0xd043fe80U,
      0x1482eb99U, 0x3533a9a8U, 0xd0b26749U, 0x17b0d1d4U, 0xcb42759fU, 0x1244395aU, 0x8d90da99U, 0x2aa81dfbU, 0x5a50cdc0U, 0x336417b0U, 0xe72edf51U, 0x6381a138U,
      0x0f8463d0U, 0x000c6c77U, 0xb7096fb4U, 0x1414f9e6U, 0x8a1291e6U, 0x30ad937eU, 0x37f6262cU, 0x4b580b56U, 0x8eee0e13U, 0x1b930397U, 0x43cb65bdU, 0x624947deU,
      0x4fb50c72U, 0xe005ef1aU, 0xbe6b405aU, 0xf574d77aU, 0x3ce0e936U, 0x5957c3a7U, 0x3384bc83U, 0x9859ba28U, 0x30389765U, 0x52ff6ed2U, 0x904e2714U, 0x21969b0bU,
      0xb44fe6baU, 0x592d079eU, 0x5d77afe0U, 0xb71664b6U, 0x2395de7dU, 0x22e2bdf4U, 0xb9075d44U, 0xef43b5b0U, 0x8305027dU, 0x2f86a1adU, 0x05535dafU, 0x4b2b357dU,
      0x52bf881cU, 0xd51499eaU, 0x5d0a8977U, 0xdd29ab64U, 0x7b6964deU, 0x6b3fd04dU, 0x6b4e7d89U, 0xcbf68150U, 0x4d616cfcU, 0xc56c0adcU, 0x6e380a04U, 0x8d19b11aU,
      0x56c04d74U, 0x4ede86c1U, 0xe93bf079U, 0xa07c7538U, 0x0d6b22c9U, 0x27d211e4U, 0x0a244819U, 0xba47e14dU, 0x1ba3117fU, 0xa3aaa522U, 0x61f3211dU, 0xfeba4215U,
      0x1525075aU, 0x224cbd8cU, 0x13ee7fb2U, 0x6445c36dU, 0x78af04adU, 0x3d0f4cdbU, 0x24c08354U, 0xf4c23f26U, 0x2b0416dbU, 0x97cfd1bcU, 0xe843e7baU, 0x07804243U,
      0x14c66543U, 0x8a90d8aaU, 0x04a27792U, 0x2ea1c360U}}};

static uint32_t xx_tarx2_blowfish_f(uint32_t value)
{
    const xx_tarx2_cipher *cipher = &xx_tarx2_state;
    return ((cipher->s[0][(value >> 24U) & 255U] + cipher->s[1][(value >> 16U) & 255U]) ^ cipher->s[2][(value >> 8U) & 255U]) + cipher->s[3][value & 255U];
}

static void xx_tarx2_blowfish_encrypt_block(uint32_t *left, uint32_t *right)
{
    uint32_t low = *left;
    uint32_t high = *right;
    unsigned round;
    for (round = 0U; round < 16U; ++round) {
        uint32_t swap;
        low ^= xx_tarx2_state.p[round];
        high ^= xx_tarx2_blowfish_f(low);
        swap = low;
        low = high;
        high = swap;
    }
    *left = high ^ xx_tarx2_state.p[17U];
    *right = low ^ xx_tarx2_state.p[16U];
}

static void xx_tarx2_blowfish_decrypt_block(uint32_t *left, uint32_t *right)
{
    uint32_t low = *left;
    uint32_t high = *right;
    int round;
    for (round = 17; round > 1; --round) {
        uint32_t swap;
        low ^= xx_tarx2_state.p[(unsigned)round];
        high ^= xx_tarx2_blowfish_f(low);
        swap = low;
        low = high;
        high = swap;
    }
    *left = high ^ xx_tarx2_state.p[0U];
    *right = low ^ xx_tarx2_state.p[1U];
}

static bool xx_tarx2_decrypt_blocks(const uint8_t *source, uint8_t *destination, size_t size)
{
    size_t offset;
    if ((!source && size != 0U) || (!destination && size != 0U) || (size % XX_TARX2_BLOCK_SIZE) != 0U) {
        return false;
    }
    for (offset = 0U; offset < size; offset += XX_TARX2_BLOCK_SIZE) {
        uint32_t left = xx_data_get_u32(source + offset, 4, 0, false);
        uint32_t right = xx_data_get_u32(source + offset + 4U, 4, 0, false);
        xx_tarx2_blowfish_decrypt_block(&left, &right);
        xx_data_set_u32(destination + offset, 4, 0, left, true);
        xx_data_set_u32(destination + offset + 4U, 4, 0, right, true);
    }
    return true;
}

static bool xx_tarx2_read_exact_at(xx_io_device *device, int64_t offset, void *data, size_t size, size_t io_capacity)
{
    size_t done = 0U;
    if (!device || (!data && size != 0U) || offset < 0 || xx_io_seek64(device, offset, SEEK_SET) != 0) {
        return false;
    }
    while (done < size) {
        size_t request = size - done;
        if (request > io_capacity) request = io_capacity;
        ssize_t amount = xx_io_read(device, (uint8_t *)data + done, request);
        if (amount <= 0 || (size_t)amount > request) return false;
        done += (size_t)amount;
    }
    return true;
}

static ssize_t xx_tarx2_filter_read(xx_io_device *device, void *data, size_t size)
{
    xx_tarx2_filter *filter = device ? (xx_tarx2_filter *)device->priv : NULL;
    uint8_t *target = (uint8_t *)data;
    size_t remaining;
    size_t completed = 0U;
    if (!filter || !target || size == 0U) return size == 0U ? 0 : -1;
    if (filter->position < 0 || filter->position > filter->size) return -1;
    if (filter->position == filter->size) return 0;
    if (size > (size_t)PTRDIFF_MAX) size = (size_t)PTRDIFF_MAX;
    remaining = (int64_t)size > filter->size - filter->position ? (size_t)(filter->size - filter->position) : size;

    filter->failed = true;
    while (remaining != 0U) {
        size_t block_offset = (size_t)(filter->position & 7);
        if (block_offset != 0U || remaining < XX_TARX2_BLOCK_SIZE || filter->capacity < XX_TARX2_BLOCK_SIZE) {
            uint8_t encrypted[XX_TARX2_BLOCK_SIZE];
            uint8_t plain[XX_TARX2_BLOCK_SIZE];
            int64_t block_position = filter->position - (int64_t)block_offset;
            size_t copy_size = XX_TARX2_BLOCK_SIZE - block_offset;
            if (copy_size > remaining) copy_size = remaining;
            if (!xx_tarx2_read_exact_at(filter->source, filter->data_offset + block_position, encrypted, sizeof(encrypted), filter->io_capacity) ||
                !xx_tarx2_decrypt_blocks(encrypted, plain, sizeof(plain))) {
                return completed != 0U ? (ssize_t)completed : -1;
            }
            xx_mem_copy(target + completed, plain + block_offset, copy_size);
            filter->position += (int64_t)copy_size;
            completed += copy_size;
            remaining -= copy_size;
        } else {
            size_t block_size = remaining & ~(size_t)7U;
            if (block_size > filter->capacity) block_size = filter->capacity;
            if (!xx_tarx2_read_exact_at(filter->source, filter->data_offset + filter->position, filter->encrypted, block_size, filter->io_capacity) ||
                !xx_tarx2_decrypt_blocks(filter->encrypted, target + completed, block_size)) {
                return completed != 0U ? (ssize_t)completed : -1;
            }
            filter->position += (int64_t)block_size;
            completed += block_size;
            remaining -= block_size;
        }
    }
    filter->failed = false;
    return (ssize_t)completed;
}

static int xx_tarx2_filter_seek64(xx_io_device *device, int64_t offset, int whence)
{
    xx_tarx2_filter *filter = device ? (xx_tarx2_filter *)device->priv : NULL;
    int64_t base;
    if (!filter) return -1;
    switch (whence) {
        case SEEK_SET: base = 0; break;
        case SEEK_CUR: base = filter->position; break;
        case SEEK_END: base = filter->size; break;
        default: return -1;
    }
    if (offset < -base || offset > filter->size - base) return -1;
    filter->position = base + offset;
    return 0;
}

static int xx_tarx2_filter_seek(xx_io_device *device, long offset, int whence)
{
    return xx_tarx2_filter_seek64(device, (int64_t)offset, whence);
}

static int64_t xx_tarx2_filter_tell(xx_io_device *device)
{
    xx_tarx2_filter *filter = device ? (xx_tarx2_filter *)device->priv : NULL;
    return filter ? filter->position : -1;
}

static int64_t xx_tarx2_filter_size(xx_io_device *device)
{
    xx_tarx2_filter *filter = device ? (xx_tarx2_filter *)device->priv : NULL;
    return filter ? filter->size : -1;
}

static bool xx_tarx2_write_all(xx_io_device *device, const void *data, size_t size, size_t io_capacity)
{
    const uint8_t *cursor = (const uint8_t *)data;
    while (size != 0U) {
        size_t request = size > io_capacity ? io_capacity : size;
        ssize_t amount = xx_io_write(device, cursor, request);
        if (amount <= 0 || (size_t)amount > request) return false;
        cursor += (size_t)amount;
        size -= (size_t)amount;
    }
    return true;
}

static ssize_t xx_tarx2_count_sink_write(xx_io_device *device, const void *data, size_t size)
{
    xx_tarx2_count_sink *sink = device ? (xx_tarx2_count_sink *)device->priv : NULL;
    if (!sink || (!data && size != 0U) || size > (uint64_t)(INT64_MAX - sink->written) || !xx_tarx2_write_all(sink->target, data, size, sink->io_capacity)) {
        if (sink) sink->failed = true;
        return -1;
    }
    sink->written += (int64_t)size;
    return (ssize_t)size;
}

static int64_t xx_tarx2_count_sink_size(xx_io_device *device)
{
    const xx_tarx2_count_sink *sink = device ? (const xx_tarx2_count_sink *)device->priv : NULL;
    return sink ? sink->written : -1;
}

static bool xx_tarx2_filter_init(xx_tarx2_filter *filter, xx_io_device *source, int64_t data_offset, int64_t size, size_t io_capacity)
{
    xx_mem_zero(filter, sizeof(*filter));
    filter->source = source;
    filter->data_offset = data_offset;
    filter->size = size;
    filter->io_capacity = io_capacity;
    filter->capacity = io_capacity;
    if (filter->capacity > (SIZE_MAX >> 1)) filter->capacity = SIZE_MAX >> 1;
    if ((uint64_t)size < filter->capacity) filter->capacity = (size_t)size;
    /* Whole cipher blocks are required; sub-block settings use the fixed
     * eight-byte protocol state above instead of an ordinary bulk buffer. */
    filter->capacity &= ~(size_t)(XX_TARX2_BLOCK_SIZE - 1U);
    if (filter->capacity) {
        filter->encrypted = (uint8_t *)xx_mem_alloc(filter->capacity);
        if (!filter->encrypted) return false;
    }
    filter->device.read = xx_tarx2_filter_read;
    filter->device.seek = xx_tarx2_filter_seek;
    filter->device.seek64 = xx_tarx2_filter_seek64;
    filter->device.tell = xx_tarx2_filter_tell;
    filter->device.total_size = xx_tarx2_filter_size;
    filter->device.get_total_size = xx_tarx2_filter_size;
    filter->device.size = xx_tarx2_filter_size;
    filter->device.priv = filter;
    return true;
}

static void xx_tarx2_count_sink_init(xx_tarx2_count_sink *sink, xx_io_device *target, size_t io_capacity)
{
    xx_mem_zero(sink, sizeof(*sink));
    sink->target = target;
    sink->io_capacity = io_capacity;
    sink->device.write = xx_tarx2_count_sink_write;
    sink->device.total_size = xx_tarx2_count_sink_size;
    sink->device.get_total_size = xx_tarx2_count_sink_size;
    sink->device.size = xx_tarx2_count_sink_size;
    sink->device.priv = sink;
}

bool xx_tarx2_has_header(const uint8_t *data, size_t size)
{
    return data && size >= XX_TARX2_HEADER_SIZE && data[0] == 0x78U && data[1] == 0x76U && data[2] == 0x95U && data[3] == 0x7dU && data[8] == 0x9cU && data[9] == 0x3bU &&
           data[10] == 0xadU && data[11] == 0x45U;
}

bool xx_tarx2_encrypt_blocks(const uint8_t *source, uint8_t *destination, size_t size)
{
    size_t offset;
    if ((!source && size != 0U) || (!destination && size != 0U) || (size % XX_TARX2_BLOCK_SIZE) != 0U) {
        return false;
    }
    for (offset = 0U; offset < size; offset += XX_TARX2_BLOCK_SIZE) {
        uint32_t left = xx_data_get_u32(source + offset, 4, 0, true);
        uint32_t right = xx_data_get_u32(source + offset + 4U, 4, 0, true);
        xx_tarx2_blowfish_encrypt_block(&left, &right);
        xx_data_set_u32(destination + offset, 4, 0, left, false);
        xx_data_set_u32(destination + offset + 4U, 4, 0, right, false);
    }
    return true;
}

bool xx_tarx2_decode_device(xx_io_device *source, int64_t source_offset, int64_t source_size, xx_io_device *destination, int64_t *output_size, xx_pd_struct *pd)
{
    const size_t io_capacity = xx_get_file_buffer_size();
    uint8_t header[XX_TARX2_HEADER_SIZE];
    xx_tarx2_filter filter;
    xx_tarx2_count_sink sink;
    int64_t total_size;
    int64_t encrypted_size;
    int64_t stream_size;
    bool result;
    if (output_size) *output_size = -1;
    if (!source || !destination || source_offset < 0 || source_size < (int64_t)(XX_TARX2_HEADER_SIZE + XX_TARX2_BLOCK_SIZE) || source_size > XX_TARX2_MAX_INPUT_SIZE ||
        (pd && xx_pd_is_stopped(pd))) {
        return false;
    }
    total_size = xx_io_total_size(source);
    if (total_size < source_offset || source_size > total_size - source_offset || !xx_tarx2_read_exact_at(source, source_offset, header, sizeof(header), io_capacity) ||
        !xx_tarx2_has_header(header, sizeof(header))) {
        return false;
    }
    encrypted_size = (source_size - (int64_t)XX_TARX2_HEADER_SIZE) & ~(int64_t)(XX_TARX2_BLOCK_SIZE - 1U);
    if (encrypted_size < (int64_t)XX_TARX2_BLOCK_SIZE) return false;
    if (!xx_tarx2_filter_init(&filter, source, source_offset + (int64_t)XX_TARX2_HEADER_SIZE, encrypted_size, io_capacity)) return false;
    xx_tarx2_count_sink_init(&sink, destination, io_capacity);
    /* The Gzip walk ends with a look for one more member, and takes a read
     * that fails there for the end of the stream. */
    result = xx_gz_decode_stream(&filter.device, 0, &sink.device, &stream_size, NULL, NULL, pd) && !filter.failed && !sink.failed;
    xx_mem_free(filter.encrypted);
    if (!result || sink.written < 0) return false;
    if (output_size) *output_size = sink.written;
    return true;
}
