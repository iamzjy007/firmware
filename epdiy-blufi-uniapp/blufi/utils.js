const ab2hex = buffer => {
  var hexArr = Array.prototype.map.call(
    new Uint8Array(buffer),
    function (bit) {
      return ('00' + bit.toString(16)).slice(-2);
    }
  );
  return hexArr;
};

const hexToBinArray = str => {
  var dec = parseInt(str, 16),
    bin = dec.toString(2),
    len = bin.length;
  if (len < 8) {
    var diff = 8 - len,
      zeros = '';
    for (var i = 0; i < diff; i++) {
      zeros += '0';
    }
    bin = zeros + bin;
  }
  return bin.split('');
};

const uint8ArrayToArray = uint8Array => {
  var array = [];
  for (var i = 0; i < uint8Array.byteLength; i++) {
    array[i] = uint8Array[i];
  }
  return array;
};

const uint8ArrayToHexArray = (uint8Array) => {
  if (!uint8Array || uint8Array.length === 0) {
    return [];
  }
  return Array.from(uint8Array, byte =>
    '0x' + byte.toString(16).padStart(2, '0').toUpperCase()
  );
};

const parseTLVWithLoop = (arr) => {
  const result = [];
  let i = 0;
  while (i < arr.length) {
    const type = arr[i];
    if (i + 2 > arr.length) throw new Error('Truncated BluFi TLV header');
    const len = arr[i + 1];
    if (i + 2 + len > arr.length) throw new Error('Truncated BluFi TLV value');
    const data = [];
    for (let j = 0; j < len; j++) {
      data.push(arr[i + 2 + j]);
    }
    result.push({ type, length: len, data });
    i += 2 + len;
  }
  return result;
};

const getCharCodeat = str => {
  var list = [];
  for (var i = 0; i < str.length; i++) {
    list.push(str.charCodeAt(i));
  }
  return list;
};

module.exports = {
  ab2hex,
  hexToBinArray,
  uint8ArrayToArray,
  uint8ArrayToHexArray,
  parseTLVWithLoop,
  getCharCodeat
};
